/*
XGPU_VULKAN_STREAM_PASSES.C

Vulkan stream auxiliary scene passes: enhanced dynamic lights (world BSP/PVS,
3D cell grid, flashlight, halos/glows), ray-traced shadows, and temporal AA
motion vectors & upscaling.
*/

#include "xgpu_vulkan_stream_internal.h"

#define XGPU_VK_HINT_COLOR_DONT_CARE (1u << 0)

extern void xgpu_vulkan_pass_next_hint(uint32_t hints);
extern int vkstream_pt_collapse_d3d8(void);
extern void vkstream_hud_batch_flush(void);
extern int vkstream_post_3d_view;


/* ---------- the enhanced dynamic lights (display.dynamic_lights; xgpu.h)

The front end works out the frame's lights and the grid's cells
(d3d8_device.c); the block and the cells are the draw set's (xgpu_vulkan.c),
written in the stream's order, and the glows are drawn here. */


_Static_assert(XGPU_DYNAMIC_LIGHTS_GRID_X == 32 && XGPU_DYNAMIC_LIGHTS_GRID_Y == 32 &&
	XGPU_DYNAMIC_LIGHTS_GRID_Z + 1 == XGPU_STREAM_DYNAMIC_LIGHTS_CELL_SLICES &&
	XGPU_DYNAMIC_LIGHTS_WORLD_SLICES == XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_SLICES &&
	XGPU_DYNAMIC_LIGHTS_WORLD_TEXELS == XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS, "the dynamic lights' texture");

_Static_assert(sizeof(struct xgpu_stream_dynamic_lights_block) == sizeof(struct xgpu_dynamic_lights_block),
	"the dynamic lights' block");

/* a glow's vertex: its light's middle and the glow's size, its color, the
corner (xgpu_spirv.h) */
struct halo_vertex
{
	float middle[4];
	float color[4];
	float corner[2];
};

int vkstream_dynamic_lights_prepare(void *context)
{
	(void)context;
	/* (made with the device: xgpu_vulkan.c draw_set_make) */
	return 1;
}

/* the world as the GPU has it (xgpu_dynamic_lights_world.h), and the
cells as the GPU has them: the stream's changes applied, with the lights
the world is walked for (made each frame) */
struct xgpu_dynamic_lights_world vkstream_lights_world;
unsigned char *vkstream_lights_cells;
/* (and the frame's block, for the ray-traced lighting: xgpu_vulkan_lt.c) */
struct xgpu_dynamic_lights_block vkstream_lights_block;

/* when the world last came (seconds of the monotonic clock) */
static double lights_world_given;

static void lights_world_publish_pvs_boxes(void)
{
	float boxes[XGPU_DYNAMIC_LIGHTS_CLUSTERS][6];
	uint32_t c;

	if (!vkstream_lights_world.bounded || !vkstream_lights_world.box)
		return;
	for (c = 0u; c < XGPU_DYNAMIC_LIGHTS_CLUSTERS; c++)
	{
		boxes[c][0] = vkstream_lights_world.box[c].lower[0];
		boxes[c][1] = vkstream_lights_world.box[c].lower[1];
		boxes[c][2] = vkstream_lights_world.box[c].lower[2];
		boxes[c][3] = vkstream_lights_world.box[c].upper[0];
		boxes[c][4] = vkstream_lights_world.box[c].upper[1];
		boxes[c][5] = vkstream_lights_world.box[c].upper[2];
	}
	pt_cluster_pvs_set_world_tree(NULL, 0u, XGPU_DYNAMIC_LIGHTS_CLUSTERS, (const float (*)[6])boxes);
}

/* the world's boxes and groups, once their thread has made them
(stream_dynamic_lights_world's convert_later): until then every light is
walked */
static void lights_world_take(void)
{
	if (xgpu_dynamic_lights_world_take(&vkstream_lights_world) && vkstream_lights_world.bounded)
	{
		host_logf(HOST_LOG_INFO, "vulkan: the dynamic lights' world: %u boxes in %u groups (%u bytes), taken %.3f ms "
			"after it came %s", vkstream_lights_world.first[XGPU_DYNAMIC_LIGHTS_CLUSTERS],
			vkstream_lights_world.group_count, vkstream_lights_world.group_bytes,
			(host_load_trace_clock(CLOCK_MONOTONIC) - lights_world_given) * 1000.0,
			vkstream_lights_world.from_cache ? "(loaded from disk cache)" : "(made on a thread of their own)");
		lights_world_publish_pvs_boxes();
	}
}

/* HALO_LIGHTS_WORLD_VERIFY: each frame's walk mask found again by testing
each cluster's boxes in turn (without their groups), and a difference
logged; the updates compared and the differences, logged now and then (-1
until read) */
static int lights_verify = -1;
static unsigned long long lights_verified, lights_verify_differences;
/* Wave 73B: set while Pure PT skips slice-0..15 voxel diff/upload so a runtime
toggle back to Classic/Hybrid re-syncs the full 3D texture on the first frame */
static int lights_cells_classic_dirty;

typedef uint64_t __attribute__((may_alias)) lights_word;

/* whether bytes bytes (a multiple of 16) at a and b are the same: their
words' differences or'd, which the compiler makes vector instructions of
(a C library's memcmp may go a byte at a time) */
static int lights_same(const void *a, const void *b, uint32_t bytes)
{
	const lights_word *x = a, *y = b;
	uint64_t difference = 0;
	uint32_t index;

	for (index = 0; index < bytes / 8; index++)
		difference |= x[index] ^ y[index];
	return !difference;
}

/* the bytes from *low to *high of the cells kept, and of the frame's (b,
which starts at base), narrowed to those from the first texel that differs
to the last (none: *low == *high), a row of 32 texels at a time first */
static void lights_changed(const unsigned char *b, uint32_t base, uint32_t *low, uint32_t *high)
{
	uint32_t from = *low, to = *high;

	while (from + 512 <= to && lights_same(vkstream_lights_cells + from, b + from - base, 512))
		from += 512;
	while (from < to && lights_same(vkstream_lights_cells + from, b + from - base, 16))
		from += 16;
	while (to >= from + 512 && lights_same(vkstream_lights_cells + to - 512, b + to - 512 - base, 512))
		to -= 512;
	while (to > from && lights_same(vkstream_lights_cells + to - 16, b + to - 16 - base, 16))
		to -= 16;
	*low = from;
	*high = to;
}

/* the frame's cells (the bytes from offset, size of them, as they are
now: the stream's version 22's the whole, a change only those that
changed) into the GPU's: only the bytes from the first texel that changed
to the last that did copied and uploaded, the walk's texels (made here,
not sent) left out of the comparison and made again */
static void dynamic_lights_cells(const struct xgpu_stream_dynamic_lights_block *block, uint32_t count,
	uint32_t offset, uint32_t size, const unsigned char *cells)
{
	enum
	{
		SLICE16 = XGPU_DYNAMIC_LIGHTS_GRID_X * XGPU_DYNAMIC_LIGHTS_GRID_Y * XGPU_DYNAMIC_LIGHTS_GRID_Z * 16,
		WALK = XGPU_DYNAMIC_LIGHTS_WORLD_WALK_TEXEL * 16,
		WALK_END = WALK + 8 * sizeof(uint32_t),
	};
	uint32_t first = DYNAMIC_LIGHTS_CELLS_SIZE, end = 0, part;
	uint32_t walk[8];

	memcpy(&vkstream_lights_block, block, sizeof(vkstream_lights_block));
	if (!vkstream_lights_cells)
		vkstream_lights_cells = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);
	if (!vkstream_lights_cells)
	{
		/* (as they come, without the world's walk) */
		if (!xgpu_vulkan_pt_on() && !offset && size == DYNAMIC_LIGHTS_CELLS_SIZE)
			xgpu_vulkan_dynamic_lights_upload(block, sizeof(*block), cells, 0, DYNAMIC_LIGHTS_CELLS_SIZE);
		return;
	}
	/* Wave 73B: In Pure PT, LT2 builds its own GPU light grid and never samples
	 * the Classic 32x32x16 3D voxel texture (slices 0..15, 256 KB) or CPU BSP
	 * walk mask — only slice-16 metadata (flashlights, cookie, panels, attenuation)
	 * is read on the CPU via xgpu_vulkan_lt2_lights.c's lt2d_texel(). Keep slice 16
	 * and the O(1) BSP cluster-AABB handoff (lights_world_take -> pt_cluster_pvs)
	 * intact while skipping the 256 KB diff, CPU BSP walk, and GPU 3D upload. */
	if (xgpu_vulkan_pt_on())
	{
		if (size && cells && offset < DYNAMIC_LIGHTS_CELLS_SIZE)
		{
			uint32_t copy_end = offset + size;
			uint32_t copy_low = offset > SLICE16 ? offset : SLICE16;

			if (copy_end > DYNAMIC_LIGHTS_CELLS_SIZE)
				copy_end = DYNAMIC_LIGHTS_CELLS_SIZE;
			if (copy_low < copy_end)
				memcpy(vkstream_lights_cells + copy_low, cells + copy_low - offset, copy_end - copy_low);
		}
		lights_world_take();
		lights_cells_classic_dirty = 1;
		return;
	}
	/* (the parts before and after the walk's texels) */
	for (part = 0; part < 2 && size; part++)
	{
		uint32_t low = part ? (offset > WALK_END ? offset : WALK_END) : offset;
		uint32_t high = part ? offset + size : (offset + size < WALK ? offset + size : WALK);

		if (low >= high)
			continue;
		lights_changed(cells, offset, &low, &high);
		if (low < high)
		{
			memcpy(vkstream_lights_cells + low, cells + low - offset, high - low);
			if (low < first)
				first = low;
			if (high > end)
				end = high;
		}
	}
	lights_world_take();
	/* Hybrid LT2 (lt_forward_light) traces RT shadow rays and never reads the Classic
	 * CPU BSP walk mask; skip xgpu_dynamic_lights_world_walked whenever LT owns lighting. */
	if (!xgpu_vulkan_lt_mode())
	{
		xgpu_dynamic_lights_world_walked(&vkstream_lights_world, (const float (*)[4])block, count, vkstream_lights_cells, walk);
		if (host_load_trace_switch("HALO_LIGHTS_WORLD_VERIFY", &lights_verify))
		{
			uint32_t scanned[8];

			xgpu_dynamic_lights_world_walked_scan(&vkstream_lights_world, (const float (*)[4])block, count, vkstream_lights_cells, scanned);
			lights_verified++;
			if (memcmp(scanned, walk, sizeof(walk)) && lights_verify_differences++ < 32)
				host_logf(HOST_LOG_WARN, "vulkan: lights world verify: update %llu differs: groups %08x %08x %08x %08x "
					"%08x %08x %08x %08x, each box %08x %08x %08x %08x %08x %08x %08x %08x", lights_verified, walk[0],
					walk[1], walk[2], walk[3], walk[4], walk[5], walk[6], walk[7], scanned[0], scanned[1], scanned[2],
					scanned[3], scanned[4], scanned[5], scanned[6], scanned[7]);
			if (!(lights_verified & 4095))
				host_logf(HOST_LOG_INFO, "vulkan: lights world verify: %llu updates compared, %llu differ",
					lights_verified, lights_verify_differences);
		}
		if (memcmp(vkstream_lights_cells + WALK, walk, sizeof(walk)))
		{
			memcpy(vkstream_lights_cells + WALK, walk, sizeof(walk));
			if (WALK < first)
				first = WALK;
			if (WALK_END > end)
				end = WALK_END;
		}
	}
	if (lights_cells_classic_dirty)
	{
		first = 0;
		end = DYNAMIC_LIGHTS_CELLS_SIZE;
		lights_cells_classic_dirty = 0;
	}
	xgpu_vulkan_dynamic_lights_upload(&vkstream_lights_block, sizeof(vkstream_lights_block), vkstream_lights_cells, first < end ? first : 0,
		first < end ? end : 0);
}

/* the enhanced flashlight's shadow map, as the frame's lights name a
shadowed slot (xgpu_vulkan_light_shadows.c), the stream's targets bound
again after it; not while a map is prepared */
static void dynamic_lights_flashlight(void)
{
	/* (the ray-traced lighting: its traced pass casts the flashlight's shadow) */
	if (vkstream_s->preparing || !vkstream_s->capabilities.ray_queries || !vkstream_lights_cells || xgpu_vulkan_lt_mode())
		return;
	if (xgpu_vulkan_flashlight_draw(vkstream_lights_cells))
		vkstream_targets_bind();
}

/* the light pass's restart generation the stream's lights were kept in
(xgpu_vulkan_lt_restart_generation: 0 not yet; a replay's reload, never a
live set's) */
static unsigned lights_generation;

/* a reload (a replay played from its start again: the generation raised)
lets go of every light kept, as at the stream's start, so that the frames
are drawn as the game drew them: the cells and the block (none until the
first that comes: the light pass draws nothing before it), the GPU's cells
and block zero again, the world and its boxes; the pre-pass's guides made
again (they keep the sky's pixels of the frames before); the ray-traced
scene's textures' slots given again. Never in the game (no reload). Called by
each record the light pass's state is made from (the lights, the pre-pass,
the ray-traced scene's), so that it comes before the first of them */
void vkstream_lights_restart(void)
{
	unsigned generation = xgpu_vulkan_lt_restart_generation();

	if (lights_generation == generation)
		return;
	if (lights_generation)
	{
		unsigned char *zero = calloc(1, DYNAMIC_LIGHTS_CELLS_SIZE);

		free(vkstream_lights_cells);
		vkstream_lights_cells = NULL;
		lights_cells_classic_dirty = 0;
		memset(&vkstream_lights_block, 0, sizeof(vkstream_lights_block));
		if (zero)
			xgpu_vulkan_dynamic_lights_upload(&vkstream_lights_block, sizeof(vkstream_lights_block), zero, 0, DYNAMIC_LIGHTS_CELLS_SIZE);
		free(zero);
		xgpu_dynamic_lights_world_free(&vkstream_lights_world);
		pt_cluster_pvs_set_world_tree(NULL, 0u, 0u, NULL);
		lights_world_given = 0.0;
		if (vkstream_prepass.guides)
		{
			xgpu_vulkan_lt_guides(NULL);
			if (!vkstream_prepass.inputs_aliased)
				xgpu_vulkan_image_destroy(vkstream_prepass.guides);
			vkstream_prepass.guides = NULL;
		}
		if (vkstream_prepass.inputs_aliased)
		{
			vkstream_prepass.inputs = NULL;
			vkstream_prepass.inputs_aliased = 0;
			vkstream_prepass.pt_native = 0;
		}
		xgpu_vulkan_rt_textures_again();
	}
	lights_generation = generation;
}

void vkstream_dynamic_lights_upload(void *context, const struct xgpu_stream_dynamic_lights_upload *record)
{
	const void *cells = host_pointer(record->cells);

	(void)context;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	vkstream_lights_restart();
	if (!cells || record->size != DYNAMIC_LIGHTS_CELLS_SIZE)
		return;
	dynamic_lights_cells(&record->block, record->count, 0, DYNAMIC_LIGHTS_CELLS_SIZE, cells);
	dynamic_lights_flashlight();
}

void vkstream_dynamic_lights_change(void *context, const struct xgpu_stream_dynamic_lights_change *record)
{
	const void *cells = record->size ? host_pointer(record->cells) : NULL;

	(void)context;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	vkstream_lights_restart();
	if (record->size && !cells)
		return;
	dynamic_lights_cells(&record->block, record->count, record->offset, record->size, cells);
	dynamic_lights_flashlight();
}

void vkstream_dynamic_lights_world(void *context, const struct xgpu_stream_dynamic_lights_world *record)
{
	const void *texels = host_pointer(record->texels);

	(void)context;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	vkstream_lights_restart();
	if (!texels || !record->count || record->count > XGPU_STREAM_DYNAMIC_LIGHTS_WORLD_TEXELS)
		return;
	if (host_load_trace_switch("HALO_LIGHTS_WORLD_VERIFY", &lights_verify))
		host_logf(HOST_LOG_INFO, "vulkan: lights world verify: %llu updates compared, %llu differ (a new world)",
			lights_verified, lights_verify_differences);
	/* (its clusters' boxes, in groups that a light's test of them walks,
	made on a thread of their own: a large world's held the frame for 80 ms
	as a structure was switched to; lights_world_take) */
	lights_world_given = host_load_trace_clock(CLOCK_MONOTONIC);
	if (!xgpu_dynamic_lights_world_convert_later(&vkstream_lights_world, (const uint32_t (*)[4])texels, record->count))
		host_logf(HOST_LOG_WARN, "vulkan: the dynamic lights' world (%u texels) could not be made: its lights reach "
			"every cluster", record->count);
	else if (vkstream_lights_world.game_nodes)
		host_logf(HOST_LOG_INFO, "vulkan: the dynamic lights' world: %u nodes, %u deep (the game's %u, %u deep)",
			vkstream_lights_world.nodes, vkstream_lights_world.depth, vkstream_lights_world.game_nodes, vkstream_lights_world.game_depth);
	if (vkstream_lights_world.count)
		xgpu_vulkan_dynamic_lights_world(vkstream_lights_world.texels, vkstream_lights_world.count);
	if (vkstream_lights_world.texels && vkstream_lights_world.count > 0u &&
		!(vkstream_lights_world.texels[0][0] == 0u && vkstream_lights_world.texels[0][1] == XGPU_DYNAMIC_LIGHTS_WORLD_NONE))
	{
		pt_cluster_pvs_set_world_tree((const float *)vkstream_lights_world.texels, vkstream_lights_world.count,
			XGPU_DYNAMIC_LIGHTS_CLUSTERS, NULL);
		if (vkstream_lights_world.bounded)
			lights_world_publish_pvs_boxes();
	}
	else
	{
		pt_cluster_pvs_set_world_tree(NULL, 0u, 0u, NULL);
	}
}

/* a glow's shaders for its layers' slot (0: the screen's target, 1: the VR
mode's eyes, 2: its eyes foveated: there, the light the bolt scatters toward
each eye), made the first time; 0 if they cannot be */
static int halo_shaders(int slot)
{
	static const char *const names[3] = { "halo", "glow_view1", "glow_view1_fovea1" };
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;
	char name[32];

	if (vkstream_s->halo_vertex[slot] && vkstream_s->halo_pixel[slot])
		return 1;
	if (vkstream_s->halo_failed[slot])
		return 0;
	vkstream_s->halo_failed[slot] = 1;
	memset(&options, 0, sizeof(options));
	options.multiview = slot ? XGPU_MULTIVIEW_EYES : XGPU_MULTIVIEW_NONE;
	options.foveated = slot == 2;
	options.effect = slot ? XGPU_SPIRV_EFFECT_SOFT : XGPU_SPIRV_EFFECT_NONE;
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	if (xgpu_spirv_halo_vertex_shader(&options, &module))
	{
		snprintf(name, sizeof(name), "%s_vertex", names[slot]);
		vkstream_shader_dump(name, &module);
		vkstream_s->halo_vertex[slot] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (xgpu_spirv_halo_pixel_shader(&options, &module))
	{
		snprintf(name, sizeof(name), "%s_pixel", names[slot]);
		vkstream_shader_dump(name, &module);
		vkstream_s->halo_pixel[slot] = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (!vkstream_s->halo_vertex[slot] || !vkstream_s->halo_pixel[slot])
	{
		host_logf(HOST_LOG_WARN, "vulkan: the dynamic lights' glows' shaders cannot be made");
		return 0;
	}
	vkstream_s->halo_failed[slot] = 0;
	return 1;
}

/* the depth buffer's value for a distance from the camera, alpha + beta /
distance (beta less than 0: nearer, less), from two points ahead; and the
softness, world units */
static void halo_depth_parameters(const struct xgpu_stream_dynamic_lights_halos *record, float parameters[4])
{
	const float (*c)[4] = (const float (*)[4])record->projection;
	float forward[3], z[2], w[2], a, b, scale_z, near_z, far_z, length;
	int point, axis;

	/* (the camera's forward: the projection's w row) */
	for (axis = 0; axis < 3; axis++)
		forward[axis] = c[3][axis];
	length = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	for (point = 0; point < 2; point++)
	{
		float t = point ? 64.0f : 1.0f;
		float p[3];

		for (axis = 0; axis < 3; axis++)
			p[axis] = record->camera[axis] + forward[axis] / (length > 0.0f ? length : 1.0f) * t;
		z[point] = c[2][0] * p[0] + c[2][1] * p[1] + c[2][2] * p[2] + c[2][3];
		w[point] = c[3][0] * p[0] + c[3][1] * p[1] + c[3][2] * p[2] + c[3][3];
	}
	b = (z[0] / w[0] - z[1] / w[1]) / (1.0f / w[0] - 1.0f / w[1]);
	a = z[0] / w[0] - b / w[0];
	scale_z = record->viewport_scale[2] != 0.0f ? record->viewport_scale[2] : 1.0f;
	near_z = vkstream_s->dynamic.depth_range[0] >= 0.0f && vkstream_s->dynamic.depth_range[0] <= 1.0f ?
		vkstream_s->dynamic.depth_range[0] : 0.0f;
	far_z = vkstream_s->dynamic.depth_range[1] >= 0.0f && vkstream_s->dynamic.depth_range[1] <= 1.0f ?
		vkstream_s->dynamic.depth_range[1] : 1.0f;
	parameters[0] = near_z + (far_z - near_z) * (a * c[4][2] + c[5][2] - record->viewport_offset[2]) / scale_z;
	parameters[1] = (far_z - near_z) * b * c[4][2] / scale_z;
	parameters[2] = record->softness;
	parameters[3] = 0.0f;
}

/* the VR mode's glows' constants and uniforms (xgpu_spirv.h): each view's
clip transform, unprojection and eye; the head's centre and the distance
ahead of it of the quad drawn with the head in a glow (three times the near
plane's), its right, up and forward (the world's projection's w row). 0 if
the views cannot be made. */
static int glow_constants(const struct xgpu_stream_dynamic_lights_halos *record, struct xgpu_spirv_uniforms *uniforms,
	float (*constants)[4])
{
	float clip[4][4][4], forward[3], length, near_point[4], ahead = 0.0f;
	const float (*unproject)[4] = (const float (*)[4])uniforms->effect_unproject[0];
	int views = vkstream_effect_views(uniforms, (const float (*)[4])record->projection, record->viewport_scale,
		record->viewport_offset, record->screen_offset, 0, uniforms->effect_unproject, uniforms->effect_eye, clip), view, row,
		axis;

	if (!views)
		return 0;
	for (view = 0; view < views; view++)
		for (row = 0; row < 4; row++)
			memcpy(constants[XGPU_SPIRV_GLOW_CLIP + view * 4 + row], clip[view][row], sizeof(clip[0][0]));
	/* the near plane's distance: the middle pixel at the least depth */
	for (axis = 0; axis < 4; axis++)
		near_point[axis] = unproject[0][axis] * ((float)vkstream_s->dynamic.viewport[0] + 0.5f * vkstream_s->dynamic.viewport[2]) +
			unproject[1][axis] * ((float)vkstream_s->dynamic.viewport[1] + 0.5f * vkstream_s->dynamic.viewport[3]) +
			unproject[2][axis] * (vkstream_s->dynamic.depth_range[0] >= 0.0f && vkstream_s->dynamic.depth_range[0] <= 1.0f ?
			vkstream_s->dynamic.depth_range[0] : 0.0f) + unproject[3][axis];
	if (near_point[3] != 0.0f)
	{
		for (axis = 0; axis < 3; axis++)
		{
			float offset = near_point[axis] / near_point[3] - uniforms->effect_eye[0][axis];

			ahead += offset * offset;
		}
		ahead = sqrtf(ahead);
	}
	ahead = 3.0f * ahead > 0.01f ? 3.0f * ahead : 0.01f;
	memcpy(constants[XGPU_SPIRV_GLOW_HEAD], record->camera, sizeof(record->camera));
	constants[XGPU_SPIRV_GLOW_HEAD][3] = ahead;
	memcpy(constants[XGPU_SPIRV_GLOW_AXES], record->camera_right, sizeof(record->camera_right));
	memcpy(constants[XGPU_SPIRV_GLOW_AXES + 1], record->camera_up, sizeof(record->camera_up));
	for (axis = 0; axis < 3; axis++)
		forward[axis] = record->projection[3][axis];
	length = sqrtf(forward[0] * forward[0] + forward[1] * forward[1] + forward[2] * forward[2]);
	for (axis = 0; axis < 3; axis++)
		constants[XGPU_SPIRV_GLOW_AXES + 2][axis] = length > 0.0f ? forward[axis] / length : 0.0f;
	return 1;
}

/* the glows of the frame's bolts' lights, into the 3D view, after its
transparent geometry: added to what is there (not its alpha), into the
target without its depth, which the shader samples (resolved, where it is
multisampled), in each of the target's layers (the VR mode's eyes and
insets, in one multiview pass). In the VR mode's eyes the depth stays bound,
untested and unwritten, so that the glows are drawn in the pass the effects
sample the depth in (xgpu_vulkan_draw's reads_depth), where they were drawn
last, without a pass of their own (on a tiled GPU, the target's pixels
written out and read back) */
void vkstream_dynamic_lights_halos(void *context, const struct xgpu_stream_dynamic_lights_halos *record)
{
	static const float corners[6][2] =
	{
		{ -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f },
	};
	struct stream_target *color = vkstream_target_get(record->color), *depth = vkstream_target_get(record->depth);
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_sampler_description sampler;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	uint32_t layers = record->layers > 1 ? (uint32_t)record->layers : 1, attempt;
	int slot = layers == 1 ? 0 : layers == 2 ? 1 : 2, halo, corner, merged, split, first_person, reads_depth;
	struct xgpu_vulkan_image *copy;
	struct xgpu_vulkan_range first_person_constants;
	uint64_t before;

	(void)context;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	if (!color || !depth || color->depth || !depth->depth || record->count <= 0 ||
		(layers != 1 && layers != 2 && layers != 4) || color->layers != layers || depth->layers != layers ||
		!halo_shaders(slot))
		return;
	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.vertex_shader = vkstream_s->halo_vertex[slot];
	pipeline.pixel_shader = vkstream_s->halo_pixel[slot];
	pipeline.attributes[XGPU_SPIRV_HALO_MIDDLE].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_MIDDLE].offset = (uint16_t)offsetof(struct halo_vertex, middle);
	pipeline.attributes[XGPU_SPIRV_HALO_COLOR].format = VK_FORMAT_R32G32B32A32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_COLOR].offset = (uint16_t)offsetof(struct halo_vertex, color);
	pipeline.attributes[XGPU_SPIRV_HALO_CORNER].format = VK_FORMAT_R32G32_SFLOAT;
	pipeline.attributes[XGPU_SPIRV_HALO_CORNER].offset = (uint16_t)offsetof(struct halo_vertex, corner);
	pipeline.strides[0] = (uint16_t)sizeof(struct halo_vertex);
	pipeline.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline.blend = 1;
	pipeline.blend_source = pipeline.blend_destination = XGPU_BLEND_ONE;
	pipeline.blend_operation = XGPU_BLEND_ADD;
	pipeline.color_mask = 7;
	pipeline.color_format = xgpu_vulkan_image_description(color->image)->format;
	pipeline.samples = (uint8_t)(color->multisampled ? color->samples : 1);
	pipeline.view_mask = layers > 1 ? (uint8_t)((1u << layers) - 1) : 0;
	/* (the VR mode's eyes: drawn with the depth attachment bound, untested
	and unwritten, which the shader samples, as the effects draw: in their
	pass where they were the last drawn, not one of its own) */
	merged = layers > 1 && !color->multisampled && !depth->multisampled;
	if (merged)
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
	/* (a flat screen's: with the depth attachment bound too, untested and
	unwritten, its stencil tested: drawn apart over the world's pixels and
	the first-person weapon's, by the stencil's first bit, each with its
	projection's depth: "the first-person weapon's depth" above) */
	split = layers == 1 && !color->multisampled == !depth->multisampled;
	if (split)
	{
		pipeline.depth_format = XGPU_VULKAN_FORMAT_D24S8;
		pipeline.stencil_test = 1;
		pipeline.stencil_function = XGPU_COMPARE_EQUAL;
		pipeline.stencil_fail = pipeline.stencil_depth_fail = pipeline.stencil_pass = XGPU_STENCIL_KEEP;
		pipeline.stencil_read_mask = 1;
		pipeline.stencil_write_mask = 0;
	}
	first_person = split && vkstream_s->first_person_depth && vkstream_s->first_person_depth == record->depth;
	before = xgpu_vulkan_pipeline_count();
	if (vkstream_s->preparing)
	{
		/* (made as the map loads, as the game's pipelines are) */
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
		return;
	}
	memset(&draw, 0, sizeof(draw));
	/* (one the map's preparation missed: made on the compilers, this pass
	left out until it is, never made on the render thread in play) */
	draw.pipeline = vkstream_s->prepared ? xgpu_vulkan_pipeline_ready(&pipeline) : xgpu_vulkan_pipeline(&pipeline);
	if (vkstream_s->prepared && xgpu_vulkan_pipeline_count() != before)
	{
		vkstream_s->pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: the dynamic lights' glows, views %u, "
			"samples %u, total %u", (unsigned)layers, (unsigned)pipeline.samples, vkstream_s->pipeline_misses);
	}
	if (!draw.pipeline)
		return;
	/* the depth the scene was drawn with, in its texture (its own sampler:
	no filter) */
	vkstream_target_resolve(depth);
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	draw.textures[0].image = depth->image;
	/* (where the depth is their attachment too: native read-only depth layout
	avoids the full-res copy when HALO_VULKAN_READONLY_DEPTH is active) */
	reads_depth = merged || (split && !depth->multisampled);
	if (reads_depth && !xgpu_vulkan_readonly_depth_active() && (copy = vkstream_target_depth_sampled(depth)) != NULL)
	{
		draw.textures[0].image = copy;
		reads_depth = 0;
	}
	draw.textures[0].kind = layers > 1 ? XGPU_VULKAN_IMAGE_2D_ARRAY : XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = xgpu_vulkan_sampler(&sampler);
	/* (the viewport and depth range the 3D view was drawn with, and no
	scissor) */
	dynamic = vkstream_s->dynamic;
	memset(dynamic.scissor, 0, sizeof(dynamic.scissor));
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = (uint32_t)record->count * 6;
	draw.bindings = 1;
	/* the glows' corners, the world's projection, the camera's axes and the
	depth's parameters, and the uniforms, all in the same submission */
	for (attempt = 0; attempt < 3; attempt++)
	{
		uint64_t serial = xgpu_vulkan_serial();
		struct halo_vertex *vertices = vkstream_stream_upload(draw.count * (uint32_t)sizeof(*vertices), 16, &draw.vertices[0]);
		float (*constants)[4] = vkstream_stream_upload(CONSTANTS_RANGE, 256, &draw.constants);
		struct xgpu_spirv_uniforms *uniforms = vkstream_stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
		/* (and the weapon's pixels' own: their depth's line) */
		float (*weapon)[4] = first_person ? vkstream_stream_upload(CONSTANTS_RANGE, 256, &first_person_constants) : NULL;

		if (!vertices || !constants || !uniforms || (first_person && !weapon))
			return;
		if (serial != xgpu_vulkan_serial())
			continue;
		for (halo = 0; halo < record->count; halo++)
		{
			for (corner = 0; corner < 6; corner++)
			{
				struct halo_vertex *vertex = &vertices[halo * 6 + corner];

				memcpy(vertex->middle, record->halos[halo * 2], sizeof(vertex->middle));
				memcpy(vertex->color, record->halos[halo * 2 + 1], sizeof(vertex->color));
				if (vkstream_s->pt_linear_3d && color->pt_linear)
				{
					int c;

					for (c = 0; c < 3; c++)
						vertex->color[c] = vertex->color[c] > 0.0f ? powf(vertex->color[c], 2.2f) : 0.0f;
				}
				vertex->corner[0] = corners[corner][0];
				vertex->corner[1] = corners[corner][1];
			}
		}
		memset(constants, 0, CONSTANTS_RANGE);
		memcpy(constants[XGPU_SPIRV_HALO_PROJECTION], record->projection, sizeof(record->projection));
		memcpy(constants[XGPU_SPIRV_HALO_CAMERA_AXES], record->camera_right, sizeof(record->camera_right));
		memcpy(constants[XGPU_SPIRV_HALO_CAMERA_AXES + 1], record->camera_up, sizeof(record->camera_up));
		halo_depth_parameters(record, constants[XGPU_SPIRV_HALO_DEPTH]);
		if (weapon)
		{
			memset(weapon, 0, CONSTANTS_RANGE);
			memcpy(weapon[XGPU_SPIRV_HALO_PROJECTION], record->projection, sizeof(record->projection));
			memcpy(weapon[XGPU_SPIRV_HALO_CAMERA_AXES], record->camera_right, sizeof(record->camera_right));
			memcpy(weapon[XGPU_SPIRV_HALO_CAMERA_AXES + 1], record->camera_up, sizeof(record->camera_up));
			halo_depth_parameters(record, weapon[XGPU_SPIRV_HALO_DEPTH]);
			weapon[XGPU_SPIRV_HALO_DEPTH][0] = vkstream_s->first_person_line[0];
			weapon[XGPU_SPIRV_HALO_DEPTH][1] = vkstream_s->first_person_line[1];
		}
		memset(uniforms, 0, sizeof(*uniforms));
		memcpy(uniforms->viewport_scale, record->viewport_scale, sizeof(uniforms->viewport_scale));
		memcpy(uniforms->viewport_offset, record->viewport_offset, sizeof(uniforms->viewport_offset));
		uniforms->screen_offset = record->screen_offset;
#ifdef HALO_VR
		host_vulkan_vr_uniforms(uniforms, dynamic.viewport);
#endif
		if (layers > 1 && !glow_constants(record, uniforms, constants))
			return;
		break;
	}
	if (attempt == 3)
		return;
	if (color->multisampled)
		color->unresolved = 1;
	color->written++;
	xgpu_vulkan_lt2_bloom_invalidate_mip0();
	vkstream_coalesced_draw_flush();
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	{
		struct xgpu_vulkan_image *halo_color = color->multisampled ? color->multisampled : color->image;
		struct xgpu_vulkan_image *halo_depth = merged ? depth->image :
			split ? (depth->multisampled ? depth->multisampled : depth->image) : NULL;
		int same_targets = vkstream_s->bound_mode == 0 && vkstream_s->bound_color == halo_color &&
			vkstream_s->bound_depth == halo_depth && vkstream_s->bound_base == 0 && vkstream_s->bound_views == layers;

		if (!same_targets)
		{
			vkstream_s->bound_mode = -1;
			xgpu_vulkan_set_target_views(halo_color, halo_depth, 0, layers);
		}
		draw.reads_depth = (uint8_t)reads_depth;
		dynamic.stencil_reference = 0;
		xgpu_vulkan_draw(&draw);
		if (first_person)
		{
			dynamic.stencil_reference = 1;
			draw.constants = first_person_constants;
			xgpu_vulkan_draw(&draw);
		}
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("dynamic_lights_halos", color->image, merged || split ? depth->image : NULL, vkstream_sky.category);
		/* (the stream's targets again, for what follows) */
		if (!same_targets)
			vkstream_targets_bind();
	}
}

/* ---------- display.shadows "ray_traced" (xgpu_backend.h's
xgpu_backend_rt_shadows)

A window's casters' shadows on the level: one triangle over the 3D view's
viewport, after its lightmap pass, its pixel shader (xgpu_spirv_rt_shadows_pass)
tracing each pixel's rays through the ray-traced scene (xgpu_vulkan_rt.c,
built first) and its colour multiplied into the pixel (the classic
receivers' blend). The stencil's first bit, the models' (rasterizer_xbox_models.c's
STENCIL_MODE_WRITE), leaves their pixels, as the classic receivers' stencil
test does; the depth, sampled where it is drawn into (xgpu_vulkan_draw's
reads_depth) or resolved from its samples, finds each pixel's point. The
pipeline is made as a map is prepared, for each of its targets, once the
front end says the setting is on (a record of no casters). */

static struct
{
	VkShaderModule vertex, pixel;
	VkSampler sampler;
	int failed;
	/* the map being prepared makes the pipeline for its targets */
	int preparing;
	/* (said as the pass begins) */
	int drawn;
} rt_shadows;

static int rt_shadows_shaders(void)
{
	struct xgpu_spirv_options options;
	struct xgpu_spirv_module module;

	if (rt_shadows.failed || !vkstream_s->capabilities.ray_queries)
		return 0;
	if (rt_shadows.vertex && rt_shadows.pixel && rt_shadows.sampler)
		return 1;
	memset(&options, 0, sizeof(options));
	options.reversed_depth = XGPU_VULKAN_REVERSED_DEPTH;
	options.ray_queries = TRUE;
	if (!rt_shadows.vertex && xgpu_spirv_world_ao_pass(XGPU_SPIRV_WORLD_AO_VERTEX, &options, &module))
	{
		rt_shadows.vertex = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (!rt_shadows.pixel && xgpu_spirv_rt_shadows_pass(&options, &module))
	{
		vkstream_shader_dump("rt_shadows", &module);
		rt_shadows.pixel = xgpu_vulkan_shader(module.words, module.count);
		free(module.words);
	}
	if (!rt_shadows.sampler)
	{
		struct xgpu_vulkan_sampler_description sampler;

		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		rt_shadows.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (!rt_shadows.vertex || !rt_shadows.pixel || !rt_shadows.sampler)
	{
		host_logf(HOST_LOG_WARN, "vulkan: display.shadows \"ray_traced\"'s pass cannot be made: no shadows drawn");
		rt_shadows.failed = 1;
		return 0;
	}
	return 1;
}

/* the pass's pipeline into these targets (0: none can be) */
static int rt_shadows_pipeline(const struct stream_target *color, const struct stream_target *depth, int samples,
	struct xgpu_vulkan_pipeline_description *pipeline)
{
	if (!color || !depth || color->depth || !depth->depth || color->layers > 1 || !color->image || !depth->image ||
		!rt_shadows_shaders())
	{
		return 0;
	}
	memset(pipeline, 0, sizeof(*pipeline));
	pipeline->vertex_shader = rt_shadows.vertex;
	pipeline->pixel_shader = rt_shadows.pixel;
	pipeline->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline->blend = 1;
	pipeline->blend_source = XGPU_BLEND_ZERO;
	pipeline->blend_destination = XGPU_BLEND_SOURCE_COLOR;
	pipeline->blend_operation = XGPU_BLEND_ADD;
	pipeline->color_mask = 7;
	/* (not the first-person weapon's pixels: they have the stencil's first bit) */
	pipeline->stencil_test = 1;
	pipeline->stencil_function = XGPU_COMPARE_EQUAL;
	pipeline->stencil_fail = pipeline->stencil_depth_fail = pipeline->stencil_pass = XGPU_STENCIL_KEEP;
	pipeline->stencil_read_mask = 1;
	pipeline->stencil_write_mask = 0;
	pipeline->color_format = xgpu_vulkan_image_description(color->image)->format;
	pipeline->depth_format = xgpu_vulkan_image_description(depth->image)->format;
	pipeline->samples = (uint8_t)(samples && color->multisampled && depth->multisampled ? color->samples : 1);
	return 1;
}

/* (a map prepared: the pipeline for the targets its draws go to) */
void vkstream_rt_shadows_prepare(void)
{
	struct xgpu_vulkan_pipeline_description pipeline;

	if (rt_shadows.preparing &&
		rt_shadows_pipeline(vkstream_target_get(vkstream_s->color), vkstream_target_get(vkstream_s->depth), vkstream_s->samples, &pipeline))
	{
		(void)xgpu_vulkan_pipeline_prepare(&pipeline);
	}
}

/* the 4x4 inverse of a (rows), into inverse (rows); 0 if it has none */
static int rt_shadows_invert(const double a[4][4], double inverse[4][4])
{
	double m[4][8];
	int row, column, pivot, other;

	for (row = 0; row < 4; row++)
	{
		for (column = 0; column < 4; column++)
		{
			m[row][column] = a[row][column];
			m[row][column + 4] = row == column ? 1.0 : 0.0;
		}
	}
	for (column = 0; column < 4; column++)
	{
		pivot = column;
		for (row = column + 1; row < 4; row++)
		{
			if (fabs(m[row][column]) > fabs(m[pivot][column]))
				pivot = row;
		}
		if (fabs(m[pivot][column]) < 1.0e-300)
			return 0;
		if (pivot != column)
		{
			for (other = 0; other < 8; other++)
			{
				double swap = m[column][other];

				m[column][other] = m[pivot][other];
				m[pivot][other] = swap;
			}
		}
		{
			double scale = 1.0 / m[column][column];

			for (other = 0; other < 8; other++)
				m[column][other] *= scale;
		}
		for (row = 0; row < 4; row++)
		{
			double factor = m[row][column];

			if (row == column || factor == 0.0)
				continue;
			for (other = 0; other < 8; other++)
				m[row][other] -= factor * m[column][other];
		}
	}
	for (row = 0; row < 4; row++)
	{
		for (column = 0; column < 4; column++)
			inverse[row][column] = m[row][column + 4];
	}
	return 1;
}

/* the framebuffer's (x, y, depth, 1), times w, of a world point (rows),
as the game's programs place it (the glows' vertex shader: the world's
projection, the screen conversion and the viewport's scale and offset,
then Vulkan's viewport and depth range, rows from the top) into project
(NULL: not wanted), its inverse into unproject; the ray-traced and the
contact shadows' passes' (xgpu_vulkan_contact_shadows.h). 0 if it has none */
int xgpu_vulkan_shadows_window(const struct xgpu_stream_rt_shadows *record,
	const struct xgpu_vulkan_dynamic_state *dynamic, float project[4][4], float unproject[4][4])
{
	const float (*c)[4] = (const float (*)[4])record->projection;
	const float offsets[3] = { 0.5f + record->screen_offset, 0.5f, 0.0f };
	double ndc[3][4], window[4][4], inverse[4][4];
	double near_z = dynamic->depth_range[0], far_z = dynamic->depth_range[1];
	int axis, column;

	for (axis = 0; axis < 3; axis++)
	{
		double scale = record->viewport_scale[axis] != 0.0f ? record->viewport_scale[axis] : 1.0f;
		double shift = (double)c[5][axis] + offsets[axis] - record->viewport_offset[axis];

		for (column = 0; column < 4; column++)
			ndc[axis][column] = ((double)c[4][axis] * c[axis][column] + shift * c[3][column]) / scale;
	}
	for (column = 0; column < 4; column++)
	{
		double w = c[3][column];

		window[0][column] = dynamic->viewport[0] * w + (ndc[0][column] + w) * 0.5 * dynamic->viewport[2];
		/* (y down: the programs' y negated) */
		window[1][column] = dynamic->viewport[1] * w + (w - ndc[1][column]) * 0.5 * dynamic->viewport[3];
		window[2][column] = near_z * w + ndc[2][column] * (far_z - near_z);
		window[3][column] = w;
	}
	if (!rt_shadows_invert((const double (*)[4])window, inverse))
		return 0;
	for (axis = 0; axis < 4; axis++)
	{
		for (column = 0; column < 4; column++)
		{
			unproject[axis][column] = (float)inverse[axis][column];
			if (project)
				project[axis][column] = (float)window[axis][column];
		}
	}
	return 1;
}

/* display.rt_bounce: a window's lights that bounce (xgpu_vulkan_gi.c) */
void vkstream_rt_bounce(void *context, const struct xgpu_stream_rt_bounce *record)
{
	(void)context;
	vkstream_glass_batch_flush();
	vkstream_coalesced_draw_flush();
	if (vkstream_s->preparing || !vkstream_s->capabilities.ray_queries)
		return;
	xgpu_vulkan_rt_bounce_lights(record);
}

void vkstream_rt_shadows(void *context, const struct xgpu_stream_rt_shadows *record)
{
	struct stream_target *color, *depth;
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	float (*header)[4], (*casters)[4];
	uint64_t before, serial;
	int multisampled, attempt, reads_depth;
	struct xgpu_vulkan_image *copy;

	(void)context;
	vkstream_glass_batch_flush();
	vkstream_hud_batch_flush();
	vkstream_coalesced_draw_flush();
	if (!vkstream_s->capabilities.ray_queries)
		return;
	if (vkstream_s->preparing)
	{
		if (vkstream_pt_primary_preparing())
		{
			vkstream_s->pt_lean_prepared = 1;
			vkstream_s->prepare_skipped++;
			return;
		}
		rt_shadows.preparing = 1;
		vkstream_rt_shadows_prepare();
		/* (and the dynamic lights' shadows' passes: xgpu_vulkan_light_shadows.c) */
		xgpu_vulkan_light_shadows_prepare(vkstream_s->capabilities.ray_queries);
		return;
	}
	if (record->count <= 0)
		return;
	color = vkstream_target_get(record->color);
	depth = vkstream_target_get(record->depth);
	if (!rt_shadows_pipeline(color, depth, vkstream_s->samples, &pipeline))
		return;
	before = xgpu_vulkan_pipeline_count();
	memset(&draw, 0, sizeof(draw));
	/* (one the map's preparation missed: made on the compilers, this pass
	left out until it is, never made on the render thread in play) */
	draw.pipeline = vkstream_s->prepared ? xgpu_vulkan_pipeline_ready(&pipeline) : xgpu_vulkan_pipeline(&pipeline);
	if (vkstream_s->prepared && xgpu_vulkan_pipeline_count() != before &&
		!(vkstream_s->pt_lean_prepared && !vkstream_pt_primary_wanted()))
	{
		vkstream_s->pipeline_misses++;
		host_logf(HOST_LOG_WARN, "vulkan: pipeline missed map preparation: display.shadows \"ray_traced\"'s pass, "
			"samples %u, total %u", (unsigned)pipeline.samples, vkstream_s->pipeline_misses);
	}
	/* (the scene built first, in the early commands; none yet: no shadows) */
	if (!draw.pipeline || !xgpu_vulkan_rt_build())
		return;
	if (!rt_shadows.drawn)
	{
		rt_shadows.drawn = 1;
		host_logf(HOST_LOG_INFO, "vulkan: display.shadows \"ray_traced\": the shadows traced by ray queries");
	}
	dynamic = vkstream_s->dynamic;
	memset(dynamic.scissor, 0, sizeof(dynamic.scissor));
	dynamic.stencil_reference = 0;
	multisampled = vkstream_s->samples && color->multisampled && depth->multisampled;
	/* (the depth the level was drawn with, in its texture: resolved where it
	is drawn with samples, its first's) */
	if (multisampled)
		vkstream_target_resolve(depth);
	draw.textures[0].image = depth->image;
	/* (the depth their attachment too: native read-only depth layout avoids
	the full-res copy when HALO_VULKAN_READONLY_DEPTH is active) */
	reads_depth = !multisampled;
	if (reads_depth && !xgpu_vulkan_readonly_depth_active() && (copy = vkstream_target_depth_sampled(depth)) != NULL)
	{
		draw.textures[0].image = copy;
		reads_depth = 0;
	}
	draw.textures[0].kind = XGPU_VULKAN_IMAGE_2D;
	draw.textures[0].sampler = rt_shadows.sampler;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	/* (HALO_VULKAN_DRAW_TIMES: the pass's own kind) */
	draw.kind[0] = 0xfd;
	for (attempt = 0; attempt < 3; attempt++)
	{
		serial = xgpu_vulkan_serial();
		header = vkstream_stream_upload(UNIFORMS_RANGE, 256, &draw.uniforms);
		casters = vkstream_stream_upload(CONSTANTS_RANGE, 256, &draw.constants);
		if (!header || !casters)
			return;
		if (serial == xgpu_vulkan_serial())
			break;
	}
	if (attempt == 3)
		return;
	memset(header, 0, UNIFORMS_RANGE);
	if (!xgpu_vulkan_shadows_window(record, &dynamic, NULL, (float (*)[4])header))
		return;
	memcpy(header[4], record->camera, sizeof(record->camera));
	header[4][3] = (float)record->count;
	/* (checking: each volume's pixels red, its rays' hits less blue) */
	{
		const char *view = getenv("HALO_VULKAN_RT_SHADOWS_VIEW");

		header[5][0] = view && *view && strcmp(view, "0") ? 1.0f : 0.0f;
	}
	memset(casters, 0, CONSTANTS_RANGE);
	memcpy(casters, record->casters, (size_t)record->count * sizeof(record->casters[0]));
	if (multisampled)
		color->unresolved = 1;
	color->written++;
	xgpu_vulkan_lt2_bloom_invalidate_mip0();
	vkstream_coalesced_draw_flush();
	if (vkstream_pending_clear.active)
		vkstream_pending_clear_flush(1, 1, 0);
	vkstream_s->bound_mode = -1;
	xgpu_vulkan_set_target_views(multisampled ? color->multisampled : color->image,
		multisampled ? depth->multisampled : depth->image, 0, 1);
	draw.reads_depth = (uint8_t)reads_depth;
	xgpu_vulkan_draw(&draw);
	/* (the stream's targets again, for what follows) */
	vkstream_targets_bind();
}


VkShaderModule vkstream_motion_resolve_lt2_shader(void)
{
	unsigned gen = xgpu_vulkan_lt_kernels_generation();
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();

	if ((vkstream_motion.resolve_lt2 || vkstream_motion.resolve_lt2_failed) &&
		(vkstream_motion.resolve_lt2_gen != gen || vkstream_motion.resolve_lt2_reloads != reloads))
	{
		vkstream_motion.resolve_lt2 = VK_NULL_HANDLE;
		vkstream_motion.resolve_lt2_failed = 0;
	}
	if (vkstream_motion.resolve_lt2_failed)
		return VK_NULL_HANDLE;
	if (!vkstream_motion.resolve_lt2)
	{
		vkstream_motion.resolve_lt2 = xgpu_vulkan_lt2_kernel("lt2_motion_resolve.frag");
		vkstream_motion.resolve_lt2_gen = gen;
		vkstream_motion.resolve_lt2_reloads = reloads;
		if (!vkstream_motion.resolve_lt2)
			vkstream_motion.resolve_lt2_failed = 1;
	}
	return vkstream_motion.resolve_lt2;
}


/* ---------- display.temporal_aa's motion (xgpu_stream.h's MOTION)

A window's objects draw their motion beside their colour: the targets' pass
has the objects' image as its second attachment (xgpu_vulkan_set_motion_
target), each draw that writes depth and blends nothing with its
pipeline's variant whose shaders write it (xgpu_spirv_options' motion: its
vertex program run again on the previous frame's registers, uploaded with
this frame's), the others through it, writing none. The window whole, its
motion is resolved over its corners (tools/vulkan_post_shaders.py's
MOTION_RESOLVE_SOURCE): an object's where its depth is still the pixel's
(nothing drew over it since), the camera's from the depth elsewhere (the
level, the sky, whatever drew over an object). debug.motion_vectors then
draws it over the view (MOTION_VIEW_SOURCE). With multisampling, or views
(VR's eyes), no motion is drawn: the objects' attachment is the target's
own image's, one sample, one layer. */

/* the variants' tables, made once (0: none can be) */
int vkstream_motion_tables(void)
{
	if (vkstream_motion.entries)
		return 1;
	vkstream_motion.entries = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_motion.entries));
	vkstream_motion.definitions = calloc(XGPU_STREAM_PIPELINES, sizeof(*vkstream_motion.definitions));
	if (vkstream_motion.entries && vkstream_motion.definitions)
		return 1;
	free(vkstream_motion.entries);
	free(vkstream_motion.definitions);
	vkstream_motion.entries = NULL;
	vkstream_motion.definitions = NULL;
	return 0;
}

/* whether a pipeline's draws write the motion: opaque (depth tested and
written, nothing blended, in the fixed function or the shader) and of no
views */
int vkstream_motion_writer(const struct xgpu_stream_pipeline_define *definition)
{
	const struct xgpu_stream_pipeline_key *key = &definition->key;

	return key->depth_test && key->depth_write && !key->blend && key->color_mask && !key->pixel.source_blend &&
		key->views <= 1 && !key->pixel.vr_effect && !XGPU_HDR_SHADER_BLENDS(key->pixel.hdr);
}

static struct xgpu_vulkan_image *motion_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height)
		return image;
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	/* Wave 75C: RG16F motion target supports direct compute/fragment imageStore in Mode 2 VisBuf
	 * while retaining TARGET usage for fallback motion_pass_draw(). */
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET |
		(format == XGPU_VULKAN_FORMAT_RG16F ? XGPU_VULKAN_USAGE_COMPUTE : 0u);
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static int motion_resolve_seen;
static uint64_t motion_last_resolve_frame;

/* Wave 75C: Provide the RG16F motion image to Mode 2 VisBuf primary shading so
 * classify/shade/clutter write final motion vectors directly in-register and
 * XGPU_MOTION_RESOLVE can skip its full-screen G-buffer read pass. Only active
 * when XGPU_MOTION_RESOLVE ran on the prior frame (zero overhead when TAA is off). */
struct xgpu_vulkan_image *vkstream_motion_for_primary(uint32_t width, uint32_t height)
{
	uint64_t frame;

	if (!vkstream_motion.on || !width || !height)
		return NULL;
	frame = xgpu_vulkan_frame_number();
	if (!motion_resolve_seen || frame < motion_last_resolve_frame || frame > motion_last_resolve_frame + 1u)
		return NULL;
	vkstream_motion.motion = motion_image(vkstream_motion.motion, XGPU_VULKAN_FORMAT_RG16F, width, height);
	return vkstream_motion.motion;
}

/* 1x1 RGBA32F zero image bound as objects_texture in XGPU_MOTION_RESOLVE when
no draw wrote motion.drawn (avoids clearing 132 MB 4K RGBA32F on frames where
all opaque models/FP weapons were skipped in Pass 2) */
static struct xgpu_vulkan_image *motion_zero_image(void)
{
	static const float zero[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

	if (!vkstream_motion.zero)
	{
		struct xgpu_vulkan_image_description description;

		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA32F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED;
		description.width = description.height = description.depth_or_layers = description.levels = 1;
		vkstream_motion.zero = xgpu_vulkan_image_create(&description);
		if (vkstream_motion.zero)
			xgpu_vulkan_image_upload(vkstream_motion.zero, 0, 0, 0, 0, 0, 1, 1, 1, zero, sizeof(zero), sizeof(zero));
	}
	return vkstream_motion.zero;
}

/* flush the deferred motion.drawn clear and bind it as the extra motion
attachment on the first unskipped motion-writing draw */
int vkstream_motion_drawn_flush(void)
{
	static const float none[4];
	int32_t whole[1][4];

	if (!vkstream_motion.drawn_dirty)
		return 1;
	if (!vkstream_motion.drawn_target_image || !vkstream_motion.drawn_width || !vkstream_motion.drawn_height)
		return 0;
	xgpu_vulkan_pass_owner(PASS_OWNER_MOTION);
	vkstream_motion.drawn = motion_image(vkstream_motion.drawn, XGPU_VULKAN_FORMAT_RGBA32F, vkstream_motion.drawn_width, vkstream_motion.drawn_height);
	if (!vkstream_motion.drawn)
	{
		xgpu_vulkan_pass_owner(NULL);
		return 0;
	}
	vkstream_coalesced_draw_flush();
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("pre_motion_drawn", vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
	vkstream_s->bound_mode = -1;
	/* (nothing drawn: alpha 0) */
	xgpu_vulkan_set_target_views(vkstream_motion.drawn, NULL, 0, 1);
	whole[0][0] = whole[0][1] = 0;
	whole[0][2] = (int32_t)vkstream_motion.drawn_width;
	whole[0][3] = (int32_t)vkstream_motion.drawn_height;
	xgpu_vulkan_clear((const int32_t (*)[4])whole, 1, XGPU_VULKAN_CLEAR_COLOR | XGPU_VULKAN_CLEAR_CHANNELS, none,
		1.0f, 0);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("motion_drawn_clear", vkstream_motion.drawn, NULL, vkstream_sky.category);
	xgpu_vulkan_pass_owner(NULL);
	xgpu_vulkan_set_motion_target(vkstream_motion.drawn, vkstream_motion.drawn_target_image);
	vkstream_motion.drawn_dirty = 0;
	vkstream_motion.drawn_written = 1;
	vkstream_targets_bind();
	return 1;
}

/* the passes' shaders and sampler (0 if they cannot be made) */
static int motion_passes(void)
{
	struct xgpu_vulkan_sampler_description sampler;

	if (vkstream_motion.failed)
		return 0;
	if (!vkstream_motion.vertex)
		vkstream_motion.vertex = xgpu_vulkan_shader(xgpu_vulkan_post_vertex.words, xgpu_vulkan_post_vertex.count);
	if (!vkstream_motion.resolve)
		vkstream_motion.resolve = xgpu_vulkan_shader(xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_RESOLVE].words,
			xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_RESOLVE].count);
	if (!vkstream_motion.view)
		vkstream_motion.view = xgpu_vulkan_shader(xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_VIEW].words,
			xgpu_vulkan_post_programs[XGPU_VULKAN_POST_MOTION_VIEW].count);
	if (!vkstream_motion.sampler)
	{
		memset(&sampler, 0, sizeof(sampler));
		sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
		sampler.mip = XGPU_VULKAN_MIP_NONE;
		sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
		sampler.anisotropy = 1;
		vkstream_motion.sampler = xgpu_vulkan_sampler(&sampler);
	}
	if (vkstream_motion.vertex && vkstream_motion.resolve && vkstream_motion.view && vkstream_motion.sampler)
		return 1;
	host_logf(HOST_LOG_WARN, "vulkan: display.temporal_aa's motion passes cannot be made: no motion is found");
	vkstream_motion.failed = 1;
	return 0;
}

/* a pass's triangle over the rectangle into an image, sampling up to five */
static void motion_pass_draw(VkShaderModule pixel_shader, struct xgpu_vulkan_image *into, uint8_t color_mask,
	const int32_t rectangle[4], struct xgpu_vulkan_image *image0, struct xgpu_vulkan_image *image1,
	struct xgpu_vulkan_image *image2, struct xgpu_vulkan_image *image3, struct xgpu_vulkan_image *image4,
	const struct xgpu_vulkan_post_uniforms *uniforms)
{
	struct xgpu_vulkan_pipeline_description pipeline;
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	struct xgpu_vulkan_image *images[5] = { image0, image1, image2, image3, image4 };
	void *bytes;
	int stage;

	memset(&pipeline, 0, sizeof(pipeline));
	pipeline.vertex_shader = vkstream_motion.vertex;
	pipeline.pixel_shader = pixel_shader;
	pipeline.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	pipeline.color_mask = color_mask;
	pipeline.color_format = xgpu_vulkan_image_description(into)->format;
	pipeline.samples = 1;
	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline(&pipeline);
	if (!draw.pipeline)
		return;
	for (stage = 0; stage < 5; stage++)
	{
		draw.textures[stage].image = images[stage];
		draw.textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[stage].sampler = vkstream_motion.sampler;
	}
	/* (the draw set's constants' range, which the uniforms' share) */
	bytes = vkstream_stream_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	vkstream_coalesced_draw_flush();
	vkstream_s->bound_mode = -1;
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	if (vkstream_pt_collapse_d3d8() && color_mask == 15)
	{
		const struct xgpu_vulkan_image_description *desc = xgpu_vulkan_image_description(into);

		if (desc && rectangle[0] <= 0 && rectangle[1] <= 0 &&
			rectangle[2] >= (int32_t)desc->width && rectangle[3] >= (int32_t)desc->height)
			xgpu_vulkan_pass_next_hint(XGPU_VK_HINT_COLOR_DONT_CARE);
	}
	xgpu_vulkan_draw(&draw);
}

/* corners (left, top, right, bottom) inside a target's pixels; 0 if
nothing is left */
static int motion_rectangle(const struct stream_target *target, const int32_t corners[4], int32_t rectangle[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t size = (int32_t)(axis ? target->height : target->width);

		rectangle[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
		rectangle[axis + 2] = corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
			corners[axis + 2] > size ? size : corners[axis + 2];
	}
	return rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1];
}

/* display.render_scale's view stretched (MOTION's _UPSCALE, technique 0: no
upscaler, nor any motion) over the destination's rectangle: its pixels
resolved where it is multisampled, then nearest by whole multiples and
linear, as a smaller frame is presented (xgpu_vulkan_image_stretch) */
static void view_stretch(const struct xgpu_stream_motion *record)
{
	struct stream_target *target = vkstream_target_get(record->target), *destination = vkstream_target_get(record->pad);
	struct xgpu_temporal_pass pass;
	int32_t from[4], to[4];

	memcpy(&pass, &record->pass, sizeof(pass));
	if (vkstream_s->preparing || !target || target->depth || target->layers > 1 || !destination || destination->depth ||
		destination->samples > 1 || target->format != destination->format ||
		!motion_rectangle(target, pass.corners, from) || !motion_rectangle(destination, pass.destination, to))
		return;
	xgpu_vulkan_pass_owner(PASS_OWNER_VIEW_STRETCH);
	vkstream_target_resolve(target);
	destination->written++;
	destination->pt_linear = target->pt_linear;
	xgpu_vulkan_image_stretch(target->image, from, destination->image, to);
	xgpu_vulkan_pass_owner(NULL);
	if (vkstream_pass_trace.active)
		vkstream_pt_pass_trace_mark("view_stretch", destination->image, NULL, vkstream_sky.category);
	vkstream_targets_bind();
}

void vkstream_cmd_motion(void *context, const struct xgpu_stream_motion *record)
{
	struct stream_target *target = vkstream_target_get(record->target);
	struct xgpu_temporal_pass upscale;

	(void)context;
	vkstream_glass_batch_flush();
	vkstream_hud_batch_flush();
	vkstream_coalesced_draw_flush();
	/* (display.render_scale's stretch: no motion's) */
	memcpy(&upscale, &record->pass, sizeof(upscale));
	if (record->phase == XGPU_MOTION_UPSCALE && upscale.technique == 0)
	{
		view_stretch(record);
		return;
	}
	/* (the upscaled view whole, its lens flares over its tone map:
	display.frame_generation's frame before its HUD is this one) */
	if (record->phase == XGPU_MOTION_NONE && record->pad == XGPU_MOTION_NONE_VIEW_DRAWN)
	{
		vkstream_pt_deferred_flush();
		if (vkstream_pending_clear.active)
			vkstream_pending_clear_flush(1, 1, 0);
		if (!vkstream_s->preparing && target && !target->depth && !target->multisampled)
		{
			/* Fallback for SDR (when stream_tone_map did not run): apply PT sun flare / RT weather / blasts once. */
			xgpu_vulkan_lt2_air_async_kick();
			if ((xgpu_vulkan_pt_on() || (xgpu_vulkan_lt2_on() &&
				(xgpu_vulkan_lt2_weather_kind() != 0 || xgpu_vulkan_lt2_blasts_get(NULL) > 0u))) &&
				vkstream_s->samples <= 1 && vkstream_s->views <= 1)
			{
				const struct xgpu_vulkan_image_description *desc = xgpu_vulkan_image_description(target->image);
				int32_t full_rect[4] = { 0, 0, (int32_t)desc->width, (int32_t)desc->height };
				xgpu_vulkan_lt2_bloom_validate_target(target->image, target->written);
				if (xgpu_vulkan_image_storage(target->image))
					xgpu_vulkan_lt2_sun_flare(target->image, full_rect);
				else
				{
					struct xgpu_vulkan_image *dst = vkstream_target_can_ping_pong(target, full_rect, 1) ?
						vkstream_target_ping_pong_acquire(target) : NULL;

					if (dst && xgpu_vulkan_image_storage(dst))
					{
						xgpu_vulkan_image_copy_rectangle(target->image, 0, dst, full_rect);
						if (xgpu_vulkan_lt2_sun_flare(dst, full_rect))
						{
							if (!vkstream_target_ping_pong_commit(target))
								xgpu_vulkan_image_copy_rectangle(dst, 0, target->image, full_rect);
						}
					}
					else
					{
						struct xgpu_vulkan_image *scratch = vkstream_traced_screen(desc);

						if (scratch)
						{
							xgpu_vulkan_image_copy_rectangle(target->image, 0, scratch, full_rect);
							if (xgpu_vulkan_lt2_sun_flare(scratch, full_rect))
								xgpu_vulkan_image_copy_rectangle(scratch, 0, target->image, full_rect);
						}
					}
				}
				xgpu_vulkan_dlss_rr_flush_linear(target->image);
				vkstream_targets_bind();
			}
			xgpu_vulkan_framegen_view_redrawn(target->image);
		}
		vkstream_s->pt_linear_3d = 0;
		if (target)
			target->pt_linear = 0;
		if (!vkstream_s->preparing)
			vkstream_post_3d_view = 1;
		return;
	}
	/* (the previous frame's registers this frame's, from the first: the
	game sets some of them once) */
	if (!vkstream_motion.on)
	{
		memcpy(vkstream_s->constants[XGPU_STREAM_PREVIOUS_CONSTANTS], vkstream_s->constants[0],
			XGPU_STREAM_PREVIOUS_CONSTANTS * sizeof(vkstream_s->constants[0]));
		vkstream_s->constants_both_uploaded = 0;
	}
	vkstream_motion.on = 1;
	if (vkstream_s->preparing)
	{
		/* (the objects' draws' variants that write their motion, or draw
		through it, made with the map's other pipelines: draw_pipeline; and
		display.temporal_aa "fsr"'s passes and motion resolve pipelines) */
		vkstream_motion.preparing = record->phase == XGPU_MOTION_OBJECTS_BEGIN;
		if (record->phase == XGPU_MOTION_RESOLVE)
		{
			if (vkstream_s->capabilities.temporal_fsr)
				xgpu_vulkan_fsr_prepare();
			if (motion_passes())
			{
				struct xgpu_vulkan_pipeline_description mp;
				VkShaderModule resolve_lt2;

				memset(&mp, 0, sizeof(mp));
				mp.vertex_shader = vkstream_motion.vertex;
				mp.pixel_shader = vkstream_motion.resolve;
				mp.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
				mp.color_mask = 15;
				mp.color_format = XGPU_VULKAN_FORMAT_RG16F;
				mp.samples = 1;
				(void)xgpu_vulkan_pipeline_prepare(&mp);
				if (xgpu_vulkan_lt_mode())
				{
					resolve_lt2 = vkstream_motion_resolve_lt2_shader();
					if (resolve_lt2 != VK_NULL_HANDLE)
					{
						mp.pixel_shader = resolve_lt2;
						(void)xgpu_vulkan_pipeline_prepare(&mp);
					}
				}
			}
		}
		return;
	}
	if (record->phase == XGPU_MOTION_OBJECTS_BEGIN)
	{
		if (!target || target->depth || target->samples > 1 || !vkstream_motion_tables())
			return;
		xgpu_vulkan_set_motion_target(NULL, NULL);
		vkstream_motion.objects = 1;
		vkstream_motion.drawn_dirty = 1;
		vkstream_motion.drawn_written = 0;
		vkstream_motion.drawn_target_image = target->image;
		vkstream_motion.drawn_width = target->width;
		vkstream_motion.drawn_height = target->height;
		return;
	}
	if (record->phase == XGPU_MOTION_OBJECTS_END || record->phase == XGPU_MOTION_NONE)
	{
		vkstream_motion.objects = 0;
		vkstream_motion.drawn_dirty = 0;
		vkstream_motion.drawn_target_image = NULL;
		if (record->phase == XGPU_MOTION_NONE)
			vkstream_motion.drawn_written = 0;
		xgpu_vulkan_set_motion_target(NULL, NULL);
		return;
	}
	if (record->phase == XGPU_MOTION_RESOLVE)
	{
		struct stream_target *depth = vkstream_target_get(vkstream_s->depth);
		struct xgpu_vulkan_image *objects_image;
		struct xgpu_vulkan_post_uniforms uniforms;
		int32_t rectangle[4];
		int axis;

		{
			int was_deferred = vkstream_material->pt_deferred;

			vkstream_pt_deferred_flush();
			if (was_deferred && target && target->image)
				xgpu_vulkan_lt2_bloom_sync_target(target->image, target->written);
		}
		if (vkstream_pending_clear.active)
			vkstream_pending_clear_flush(1, 1, 0);
		vkstream_decal_compose_again();
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("pre_motion_resolve", vkstream_s->bound_color, vkstream_s->bound_depth, vkstream_sky.category);
		vkstream_motion.objects = 0;
		vkstream_motion.drawn_dirty = 0;
		vkstream_motion.drawn_target_image = NULL;
		xgpu_vulkan_set_motion_target(NULL, NULL);
		/* (the technique's history begun again: milestone 2's) */
		vkstream_motion.reset = record->pass.motion[3] == 0.0f;
		memcpy(vkstream_motion.reproject, record->pass.reproject, sizeof(vkstream_motion.reproject));
		vkstream_motion.jitter[0] = record->pass.jitter[0];
		vkstream_motion.jitter[1] = record->pass.jitter[1];
		if (!target || target->depth || target->samples > 1 || !depth || !depth->depth || depth->samples > 1 ||
			!motion_passes())
		{
			vkstream_motion.drawn_written = 0;
			return;
		}
		if (vkstream_motion.drawn_written)
		{
			if (!vkstream_motion.drawn || xgpu_vulkan_image_description(vkstream_motion.drawn)->width != target->width ||
				xgpu_vulkan_image_description(vkstream_motion.drawn)->height != target->height)
			{
				vkstream_motion.drawn_written = 0;
				return;
			}
			objects_image = vkstream_motion.drawn;
		}
		else
		{
			objects_image = motion_zero_image();
			if (!objects_image)
				return;
		}
		for (axis = 0; axis < 2; axis++)
		{
			int32_t size = (int32_t)(axis ? target->height : target->width);
			const int32_t *corners = record->pass.corners;

			rectangle[axis] = corners[axis] < 0 ? 0 : corners[axis] > size ? size : corners[axis];
			rectangle[axis + 2] = corners[axis + 2] < rectangle[axis] ? rectangle[axis] :
				corners[axis + 2] > size ? size : corners[axis + 2];
		}
		if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		{
			vkstream_motion.drawn_written = 0;
			return;
		}
		{
			uint64_t frame_num = xgpu_vulkan_frame_number();
			int direct_motion_ok = 0;

			xgpu_vulkan_pass_owner(PASS_OWNER_MOTION);
			vkstream_motion.motion = motion_image(vkstream_motion.motion, XGPU_VULKAN_FORMAT_RG16F, target->width, target->height);
			if (vkstream_motion.motion)
			{
				motion_resolve_seen = 1;
				motion_last_resolve_frame = frame_num;
				direct_motion_ok = !vkstream_motion.drawn_written &&
					!vkstream_motion.reset &&
					vkstream_prepass.motion_direct_frame == frame_num &&
					vkstream_prepass.motion_direct_depth_image == depth->image &&
					!vkstream_prepass.motion_depth_snapshotted &&
					depth->depth_writes == vkstream_prepass.end_depth_writes &&
					xgpu_vulkan_lt2_primary_motion_ready(target->width, target->height, rectangle, frame_num);
				if (!direct_motion_ok || record->pass.jitter[2] != 0.0f)
				{
					memset(&uniforms, 0, sizeof(uniforms));
					uniforms.metrics[0] = 1.0f / (float)target->width;
					uniforms.metrics[1] = 1.0f / (float)target->height;
					uniforms.metrics[2] = (float)target->width;
					uniforms.metrics[3] = (float)target->height;
					uniforms.window[0] = (float)record->pass.corners[0];
					uniforms.window[1] = (float)record->pass.corners[1];
					uniforms.window[2] = (float)(record->pass.corners[2] - record->pass.corners[0]);
					uniforms.window[3] = (float)(record->pass.corners[3] - record->pass.corners[1]);
					memcpy(uniforms.reproject, record->pass.reproject, sizeof(uniforms.reproject));
					memcpy(uniforms.motion, record->pass.motion, sizeof(uniforms.motion));
					uniforms.motion[2] = XGPU_VULKAN_REVERSED_DEPTH ? 1.0f : 0.0f;
				}
				if (!direct_motion_ok)
				{
					VkShaderModule resolve_lt2 = VK_NULL_HANDLE;
					struct xgpu_vulkan_image *resolve_prepass_depth =
						vkstream_prepass.direct_depth && !vkstream_prepass.motion_depth_snapshotted ? depth->image : vkstream_prepass.depth;

					vkstream_target_resolve(depth);
					if (vkstream_material->models_motion_skipped && vkstream_prepass.inputs && vkstream_prepass.guides && resolve_prepass_depth &&
						xgpu_vulkan_image_description(vkstream_prepass.inputs)->width == target->width &&
						xgpu_vulkan_image_description(vkstream_prepass.inputs)->height == target->height &&
						xgpu_vulkan_image_description(vkstream_prepass.guides)->width == target->width &&
						xgpu_vulkan_image_description(vkstream_prepass.guides)->height == target->height &&
						xgpu_vulkan_image_description(resolve_prepass_depth)->width == target->width &&
						xgpu_vulkan_image_description(resolve_prepass_depth)->height == target->height)
						resolve_lt2 = vkstream_motion_resolve_lt2_shader();
					if (resolve_lt2 != VK_NULL_HANDLE)
					{
						/* Wave 73B: bounds.x=1 skips redundant prepass_depth fetch when direct_depth
						 * aliases depth->image; bounds.y=1 skips objects_texture when drawn_written==0. */
						uniforms.bounds[0] = (resolve_prepass_depth == depth->image) ? 1.0f : 0.0f;
						uniforms.bounds[1] = vkstream_motion.drawn_written ? 0.0f : 1.0f;
						motion_pass_draw(resolve_lt2, vkstream_motion.motion, 15, rectangle, objects_image, depth->image,
							vkstream_prepass.inputs, vkstream_prepass.guides, resolve_prepass_depth, &uniforms);
					}
					else
						motion_pass_draw(vkstream_motion.resolve, vkstream_motion.motion, 15, rectangle, objects_image, depth->image,
							NULL, NULL, NULL, &uniforms);
				}
				vkstream_material->models_motion_skipped = 0;
				/* (debug.motion_vectors: drawn over the view) */
				if (record->pass.jitter[2] != 0.0f)
				{
					target->written++;
					xgpu_vulkan_lt2_bloom_invalidate_mip0();
					motion_pass_draw(vkstream_motion.view, target->image, 7, rectangle, vkstream_motion.motion, NULL,
						NULL, NULL, NULL, &uniforms);
				}
			}
			vkstream_motion.drawn_written = 0;
			if (vkstream_pass_trace.active)
				vkstream_pt_pass_trace_mark(direct_motion_ok ? "motion_resolve_direct" : "motion_resolve",
					vkstream_motion.motion, NULL, vkstream_sky.category);
			xgpu_vulkan_pass_owner(NULL);
			if (!direct_motion_ok || record->pass.jitter[2] != 0.0f)
				vkstream_targets_bind();
		}
		return;
	}
	/* (display.temporal_aa "fsr": the window's opaque colour, for the
	reactive mask: xgpu_vulkan_fsr.c) */
	if (record->phase == XGPU_MOTION_OPAQUE)
	{
		int32_t rectangle[4];

		vkstream_pt_deferred_flush();
		if (target && target->image)
			xgpu_vulkan_lt2_bloom_sync_target(target->image, target->written);
		if (vkstream_pending_clear.active)
			vkstream_pending_clear_flush(1, 1, 0);
		if (!target || target->depth || target->samples > 1 || !motion_rectangle(target, record->pass.corners, rectangle))
			return;
		xgpu_vulkan_fsr_opaque((int)record->pass.motion[0], target->image, rectangle);
		if (vkstream_pass_trace.active)
			vkstream_pt_pass_trace_mark("motion_opaque", target->image, NULL, vkstream_sky.category);
		vkstream_targets_bind();
		return;
	}
	if (record->phase == XGPU_MOTION_UPSCALE)
	{
		struct xgpu_temporal_pass pass;
		struct xgpu_vulkan_fsr_frame frame;
		struct stream_target *depth, *dest_depth, *destination = vkstream_target_get(record->pad);

		{
			int was_deferred = vkstream_material->pt_deferred;

			vkstream_pt_deferred_flush();
			if (was_deferred && target && target->image)
				xgpu_vulkan_lt2_bloom_sync_target(target->image, target->written);
		}
		if (vkstream_pending_clear.active)
			vkstream_pending_clear_flush(1, 1, 0);
		vkstream_decal_compose_again();
		memcpy(&pass, &record->pass, sizeof(pass));
		depth = vkstream_target_get(pass.depth);
		if (!target || target->depth || target->samples > 1 || !destination || destination->depth ||
			destination->samples > 1 || !depth || !depth->depth || depth->samples > 1 || !vkstream_motion.motion ||
			xgpu_vulkan_image_description(vkstream_motion.motion)->width != target->width ||
			xgpu_vulkan_image_description(vkstream_motion.motion)->height != target->height)
			return;
		memset(&frame, 0, sizeof(frame));
		frame.color = target->image;
		frame.depth = depth->image;
		frame.motion = vkstream_motion.motion;
		frame.destination = destination->image;
		if (!motion_rectangle(target, pass.corners, frame.source) ||
			!motion_rectangle(destination, pass.destination, frame.destination_rectangle))
			return;
		frame.jitter[0] = pass.jitter[0];
		frame.jitter[1] = pass.jitter[1];
		frame.near_plane = pass.camera[0];
		frame.far_plane = pass.camera[1];
		frame.field_of_view = pass.camera[2];
		frame.meters = pass.camera[3];
		frame.reset = pass.reset != 0 || vkstream_motion.reset;
		frame.hdr = pass.hdr != 0;
		frame.sharpness = pass.sharpness > 0.0f ? pass.sharpness : 0.0f;
		destination->written++;
		/* (the technique: 2 NVIDIA DLSS, else AMD FSR) */
		xgpu_vulkan_lt2_upscaler_seen();
		/* Overlap volumetric air RT queries on vk.async_queue with DLSS-RR or FSR 4. */
		xgpu_vulkan_lt2_air_async_kick();
		{
			int upscale_rc = 0;

			if (pass.technique == 2)
				upscale_rc = xgpu_vulkan_dlss_upscale((int)pass.window, &frame);
			else
				(void)xgpu_vulkan_fsr_upscale((int)pass.window, &frame);
			if (((pass.technique == 2 && upscale_rc == 2) ||
				(pass.technique != 2 && target->pt_linear && pass.hdr)) &&
				destination->format == XGPU_VULKAN_FORMAT_RGBA16F)
			{
				destination->pt_linear = 1;
				vkstream_s->pt_linear_3d = 1;
			}
			else
			{
				destination->pt_linear = 0;
				vkstream_s->pt_linear_3d = 0;
			}
			if (pass.technique != 2)
				xgpu_vulkan_lt2_bloom_on_upscale(target->image, target->written, frame.source, target->pt_linear,
					destination->image, destination->written, destination->pt_linear);
			else
				xgpu_vulkan_lt2_bloom_invalidate_mip0();
		}
		/* (display.frame_generation: the view's depth, motion and camera,
		and the back buffer before the HUD, xgpu_vulkan_framegen.c) */
		{
			struct xgpu_vulkan_framegen_view view;

			memset(&view, 0, sizeof(view));
			view.depth = frame.depth;
			view.motion = frame.motion;
			view.destination = frame.destination;
			memcpy(view.source, frame.source, sizeof(view.source));
			memcpy(view.destination_rectangle, frame.destination_rectangle, sizeof(view.destination_rectangle));
			view.near_plane = frame.near_plane;
			view.far_plane = frame.far_plane;
			view.field_of_view = frame.field_of_view;
			memcpy(view.reproject, vkstream_motion.reproject, sizeof(view.reproject));
			view.jitter[0] = frame.jitter[0];
			view.jitter[1] = frame.jitter[1];
			view.reset = frame.reset;
			xgpu_vulkan_framegen_view(&view);
		}
		dest_depth = pass.destination_depth ? vkstream_target_get(pass.destination_depth) : NULL;
		if (dest_depth && dest_depth->depth && dest_depth->samples <= 1 && dest_depth != depth)
		{
			if (vkstream_depth_upsample_make(depth->image, dest_depth->image, frame.source, frame.destination_rectangle,
				frame.jitter, vkstream_s->first_person_depth == pass.depth))
			{
				float sx = (float)(frame.destination_rectangle[2] - frame.destination_rectangle[0]) /
					(float)(frame.source[2] - frame.source[0]);
				float sy = (float)(frame.destination_rectangle[3] - frame.destination_rectangle[1]) /
					(float)(frame.source[3] - frame.source[1]);

				dest_depth->depth_writes++;
				dest_depth->stencil_clears++;
				dest_depth->depth_cleared = NULL;
				dest_depth->depth_upsample_scale = sx > sy ? sx : sy;
				if (vkstream_s->first_person_depth == pass.depth)
					vkstream_s->first_person_depth = pass.destination_depth;
			}
		}
		if (vkstream_s->color == record->target)
			vkstream_s->color = record->pad;
		if (vkstream_material->away && vkstream_material->away_color == record->target)
			vkstream_material->away_color = record->pad;
		if (dest_depth && dest_depth != depth && vkstream_s->depth == pass.depth)
			vkstream_s->depth = pass.destination_depth;
		memcpy(vkstream_glass.corners, pass.destination, sizeof(vkstream_glass.corners));
		vkstream_s->dynamic.viewport[0] = vkstream_s->dynamic.scissor[0] = frame.destination_rectangle[0];
		vkstream_s->dynamic.viewport[1] = vkstream_s->dynamic.scissor[1] = frame.destination_rectangle[1];
		vkstream_s->dynamic.viewport[2] = vkstream_s->dynamic.scissor[2] = frame.destination_rectangle[2] -
			frame.destination_rectangle[0];
		vkstream_s->dynamic.viewport[3] = vkstream_s->dynamic.scissor[3] = frame.destination_rectangle[3] -
			frame.destination_rectangle[1];
		vkstream_s->uniforms_dirty_mask |= UNIFORMS_DIRTY_VR;
		vkstream_s->uniforms_dirty = 1;
		vkstream_s->effect_valid = 0;
		vkstream_motion.jitter[0] = vkstream_motion.jitter[1] = 0.0f;
		if (pass.technique == 2)
		{
			xgpu_vulkan_lt2_reflect_post_rr(pass.jitter, (uint32_t)(frame.source[2] - frame.source[0]),
				(uint32_t)(frame.source[3] - frame.source[1]));
			xgpu_vulkan_lt2_volume_set_corners(frame.destination_rectangle);
		}
		vkstream_targets_bind();
	}
}


void vkstream_rt_shadows_reset_preparing(void) { rt_shadows.preparing = 0; }
