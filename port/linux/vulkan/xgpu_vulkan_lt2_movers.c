/*
XGPU_VULKAN_LT2_MOVERS.C

lt2, lane G: the objects in the still light, and their shadows on it
(xgpu_vulkan_lt2.h's lane G, docs/lt2.md).

The probe grid (lt/lt2_probes.glsl, xgpu_vulkan_lt2_movers_grid.c): two
nested boxes of probes about the camera, on the world's lattice, stored as
tori, filled from the bake once it is whole (lt/lt2_probes_fill.comp), the
camera's neighbourhood first, at most LT2_PROBES_FILL_MOST probes a frame;
once a box is whole only the slabs it moves into, and the regions a change
reaches (lane D's xgpu_vulkan_lt2_lights_changed boxes), are filled again. A
probe's rays are the same every time it is filled: nothing changes while the
world is still, and there is no noise.

Each frame (lt/lt2_movers.comp): an object's pixel takes its still light from
the grid; a structure pixel takes the share of the still light the objects
leave, traced against the objects that can move (their triangles: the
scene's instances of XGPU_VULKAN_INSTANCE_MOVING) where the world AO's
proxies, copied each frame from the window's block
(xgpu_vulkan_world_ao_block's upload) into this lane's buffer, say one is
near.

The buffers (LT2_BUFFER_OWN_MOVERS's two): the window's world AO block; the
grid's state (its header, each slot's stamp, the frame's fill list:
xgpu_vulkan_lt2_movers_grid.h's words). The still lights the probes take
are lane D's, read in the kernel (lt2_lights.glsl's lt2_still_row).
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt2_movers_grid.h"
#include "xgpu_vulkan_lt_lights.h"
#include "host.h"

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#define LT2_MOVERS_STATE_BYTES ((uint32_t)LT2_PROBES_WORDS * 4u)
/* the first buffer: the window's block, then each shape's record (lt/lt2_movers_shapes.glsl's LT2_SHAPE_LIGHT_AT:
the block's words; four vec4s a shape: its shape decoded and its light) */
#define LT2_MOVERS_SHAPE_LIGHT_AT 6168u
_Static_assert(sizeof(struct xgpu_world_ao_block) == LT2_MOVERS_SHAPE_LIGHT_AT * 4u,
	"the block's words as lt/lt2_movers_shapes.glsl's LT2_SHAPE_LIGHT_AT");
/* (then each owner slot's light at its lighting points, eight words a slot: lt/lt2_movers_shapes.glsl's
LT2_OWNER_LIGHT_AT and LT2_OWNER_LIGHT_WORDS) */
#define LT2_MOVERS_PROXIES_BYTES ((uint32_t)sizeof(struct xgpu_world_ao_block) + XGPU_WORLD_AO_PROXIES_MAXIMUM * 64u + \
	XGPU_WORLD_AO_PROXIES_MAXIMUM * 32u)
/* per-in-flight-slot persistently CPU-mapped ring for movers.proxies (eliminates
per-frame upload-ring staging, vkCmdCopyBuffer, and transfer->compute barrier) */
#define LT2_MOVERS_PROXIES_SLOTS 4u
/* a change's reach past its box, for the probes that see it (world units,
and cells of a cascade's spacing) */
#define LT2_MOVERS_CHANGE_MARGIN 2.0f
#define LT2_MOVERS_CHANGE_CELLS 2.0f

static struct
{
	int made, failed;
	VkDevice device;
	PFN_vkCmdUpdateBuffer vkCmdUpdateBuffer;
	PFN_vkCmdCopyBuffer vkCmdCopyBuffer;
	PFN_vkCmdFillBuffer vkCmdFillBuffer;
	struct xgpu_vulkan_image *image, *probes;
	struct xgpu_vulkan_buffer *proxies_ring[LT2_MOVERS_PROXIES_SLOTS];
	uint64_t proxies_used[LT2_MOVERS_PROXIES_SLOTS];
	uint32_t proxies_slot;
	int proxies_ring_direct;
	struct xgpu_vulkan_buffer *proxies, *state;
	int header_uploaded;
	uint32_t header_last[LT2_PROBES_HEADER_WORDS];
	struct lt2_probes_grid grid;
	int ready, live;
	/* when the bake was last made whole (the frame's seconds) */
	float ready_at;
	/* HALO_LT2_MOVERS_DEBUG=1 (read once): the movers view shows the grid's
	state at objects' pixels (lt/lt2_movers.comp); and what was said */
	int debug_read, debug, said_live, said_fill, said_whole, said_failed, said_default;
	/* (the fill kernel's stamp the grid was last filled with: xgpu_vulkan_lt2_kernels_stamp) */
	unsigned fill_stamp;
	uint32_t fill[LT2_PROBES_FILL_MOST];
} movers;

static int lt2_movers_make(void)
{
	struct xgpu_vulkan_fsr_device device;
	uint32_t slot;
	int ring_ok = 1;

	if (movers.made || movers.failed)
		return movers.made;
	movers.failed = 1;
	xgpu_vulkan_lt2_device(&device);
	movers.device = device.device;
	if (!device.device || !device.get_device_proc_addr)
		return 0;
	movers.vkCmdUpdateBuffer = (PFN_vkCmdUpdateBuffer)device.get_device_proc_addr(device.device, "vkCmdUpdateBuffer");
	movers.vkCmdCopyBuffer = (PFN_vkCmdCopyBuffer)device.get_device_proc_addr(device.device, "vkCmdCopyBuffer");
	movers.vkCmdFillBuffer = (PFN_vkCmdFillBuffer)device.get_device_proc_addr(device.device, "vkCmdFillBuffer");
	if (!movers.vkCmdUpdateBuffer || !movers.vkCmdCopyBuffer || !movers.vkCmdFillBuffer)
		return 0;
	for (slot = 0; slot < LT2_MOVERS_PROXIES_SLOTS; slot++)
	{
		movers.proxies_ring[slot] = xgpu_vulkan_buffer_create_bar_dynamic(LT2_MOVERS_PROXIES_BYTES);
		if (!movers.proxies_ring[slot])
		{
			ring_ok = 0;
			break;
		}
	}
	if (ring_ok)
	{
		movers.proxies_ring_direct = 1;
		movers.proxies_slot = LT2_MOVERS_PROXIES_SLOTS - 1u;
		movers.proxies = movers.proxies_ring[0];
	}
	else
	{
		for (slot = 0; slot < LT2_MOVERS_PROXIES_SLOTS; slot++)
		{
			if (movers.proxies_ring[slot])
			{
				xgpu_vulkan_buffer_destroy(movers.proxies_ring[slot]);
				movers.proxies_ring[slot] = NULL;
			}
		}
		movers.proxies_ring_direct = 0;
		movers.proxies = xgpu_vulkan_lt2_buffer(LT2_MOVERS_PROXIES_BYTES);
	}
	movers.state = xgpu_vulkan_lt2_buffer(LT2_MOVERS_STATE_BYTES);
	if (!movers.proxies || !movers.state)
		return 0;
	movers.header_uploaded = 0;
	lt2_probes_grid_reset(&movers.grid);
	movers.failed = 0;
	movers.made = 1;
	return 1;
}

void xgpu_vulkan_lt2_movers_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t *row = frame->common->lane[LT2_LANE_MOVERS];
	const struct xgpu_vulkan_image *had = movers.probes;
	int ready;
	static unsigned debug_seen;

	memset(row, 0, sizeof(frame->common->lane[0]));
	movers.live = 0;
	if (!lt2_movers_make())
		return;
	movers.probes = xgpu_vulkan_lt2_image(movers.probes, XGPU_VULKAN_FORMAT_RGBA16F, LT2_PROBES_ATLAS_WIDTH,
		LT2_PROBES_ATLAS_HEIGHT);
	if (!movers.probes)
		return;
	/* (a new atlas holds nothing: every stamp is then stale) */
	if (movers.probes != had)
		lt2_probes_grid_invalidate(&movers.grid);
	/* the bake made whole (a map, a BSP, a bake made again): every probe
	filled again from it */
	ready = xgpu_vulkan_lt2_bake_ready();
	if (ready && !movers.ready)
	{
		lt2_probes_grid_invalidate(&movers.grid);
		if (movers.said_live)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 movers: the bake whole again: the grid filled again (generation %u)",
				movers.grid.generation);
		movers.ready_at = frame->seconds;
	}
	movers.ready = ready;
	/* (a reload's fill kernel drawn from now: every probe filled again with
	it, as the bake's whole again does, so its fix is seen without a load) */
	{
		static const char *const fill[] = { "lt2_probes_fill.comp" };
		unsigned stamp = xgpu_vulkan_lt2_kernels_stamp(fill, 1);

		if (stamp != movers.fill_stamp)
		{
			movers.fill_stamp = stamp;
			lt2_probes_grid_refill(&movers.grid);
			host_logf(HOST_LOG_INFO, "vulkan: lt2 movers: the probes' fill kernel reloaded: the grid filled again");
		}
	}
	lt2_probes_grid_place(&movers.grid, frame->pass->camera[0]);
	if (ready)
	{
		const float (*boxes)[2][3] = NULL;
		int count = xgpu_vulkan_lt2_lights_changed(&boxes), k, c;

		for (k = 0; boxes && k < count; k++)
			for (c = 0; c < LT2_PROBES_CASCADES; c++)
				lt2_probes_grid_changed(&movers.grid, boxes[k],
					LT2_MOVERS_CHANGE_MARGIN + LT2_MOVERS_CHANGE_CELLS * movers.grid.spacing[c]);
	}
	movers.live = ready && movers.grid.placed[0];
	if (movers.live && !movers.said_live)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 movers: the bake whole: the probe grid read and filled (generation %u)",
			movers.grid.generation);
	movers.said_live = movers.live;
	if (xgpu_vulkan_lt2_settings_fresh(&debug_seen))
	{
		const char *given = getenv("HALO_LT2_MOVERS_DEBUG");

		movers.debug_read = 1;
		movers.debug = given && atoi(given) > 0 ? atoi(given) : 0;
	}
	row[0] = (uint32_t)movers.live;
	row[1] = movers.grid.generation;
	row[2] = (uint32_t)movers.debug;
	{
		/* (HALO_LT2_MOVERS_SKIP, for measuring: 1 no shapes, 2 no probes read, 4
		the objects' shadow not resolved: lt/lt2_final.comp's lt2_movers_resolved) */
		const char *skip = getenv("HALO_LT2_MOVERS_SKIP");

		row[3] = skip ? (uint32_t)atoi(skip) : 0u;
	}
	if (movers.proxies_ring_direct)
	{
		uint64_t completed = xgpu_vulkan_completed();
		uint64_t serial = xgpu_vulkan_serial();
		uint32_t next = (movers.proxies_slot + 1u) % LT2_MOVERS_PROXIES_SLOTS;
		uint32_t k;

		for (k = 0; k < LT2_MOVERS_PROXIES_SLOTS; k++)
		{
			uint32_t cand = (next + k) % LT2_MOVERS_PROXIES_SLOTS;

			if (movers.proxies_used[cand] <= completed && movers.proxies_used[cand] != serial)
			{
				next = cand;
				break;
			}
		}
		if (movers.proxies_used[next] > completed && movers.proxies_used[next] < serial)
			xgpu_vulkan_wait(movers.proxies_used[next]);
		movers.proxies_slot = next;
		movers.proxies = movers.proxies_ring[next];
	}
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_PROBES, movers.probes);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS, movers.proxies);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_MOVERS + 1, movers.state);
}

/* the frame's uploads: the window's proxies, the grid's header, the fill
list (its count; 0 none) */
static uint32_t lt2_movers_upload(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t header[LT2_PROBES_HEADER_WORDS], count = 0;
	VkDescriptorBufferInfo block;
	VkCommandBuffer commands;
	VkBuffer state = xgpu_vulkan_buffer_handle(movers.state);
	int c, have_block, header_dirty;
	uint64_t serial;

	(void)frame;
	/* (no wait for the sky map: the probes' sky is the sky tag's, as the
	bake's, lt/lt2_sky_tag.glsl) */
	if (movers.live)
		count = lt2_probes_grid_schedule(&movers.grid, movers.fill, LT2_PROBES_FILL_MOST,
			LT2_PROBES_FILL_FIRST_MOST);
	memset(header, 0, sizeof(header));
	for (c = 0; c < LT2_PROBES_CASCADES; c++)
	{
		memcpy(&header[c * 4], movers.grid.origin[c], 3 * sizeof(int32_t));
		memcpy(&header[c * 4 + 3], &movers.grid.spacing[c], sizeof(float));
	}
	header_dirty = !movers.header_uploaded || memcmp(header, movers.header_last, sizeof(header)) != 0;

	if (movers.proxies_ring_direct)
	{
		const struct xgpu_world_ao_block *ao = xgpu_vulkan_world_ao_current();
		uint64_t completed = xgpu_vulkan_completed();
		int unused;

		serial = xgpu_vulkan_serial();
		if (movers.proxies_used[movers.proxies_slot] > completed &&
			movers.proxies_used[movers.proxies_slot] < serial)
			xgpu_vulkan_wait(movers.proxies_used[movers.proxies_slot]);
		unused = movers.proxies_used[movers.proxies_slot] != serial;
		xgpu_vulkan_buffer_write(movers.proxies, 0, ao, (uint32_t)sizeof(*ao), unused);
		movers.proxies_used[movers.proxies_slot] = xgpu_vulkan_serial();
		if (!header_dirty && !count)
			return count;
		xgpu_vulkan_outside_kernel("lt2 movers upload");
		commands = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
		if (header_dirty)
		{
			movers.vkCmdUpdateBuffer(commands, state, 0, sizeof(header), header);
			memcpy(movers.header_last, header, sizeof(header));
			movers.header_uploaded = 1;
		}
		if (count)
			movers.vkCmdUpdateBuffer(commands, state, (VkDeviceSize)LT2_PROBES_FILL_AT * 4u, count * sizeof(uint32_t),
				movers.fill);
		xgpu_vulkan_outside_end(commands);
		xgpu_vulkan_outside_kernel(NULL);
		return count;
	}

	/* (fallback when mapped proxies ring could not be created: copy the
	window's block from the upload ring into the device buffer) */
	serial = xgpu_vulkan_serial();
	have_block = xgpu_vulkan_world_ao_block(serial, &block) && block.buffer;
	if (xgpu_vulkan_serial() != serial)
		have_block = xgpu_vulkan_world_ao_block(xgpu_vulkan_serial(), &block) && block.buffer;
	xgpu_vulkan_outside_kernel("lt2 movers upload");
	commands = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	if (have_block)
	{
		VkBufferCopy copy;

		copy.srcOffset = block.offset;
		copy.dstOffset = 0;
		copy.size = sizeof(struct xgpu_world_ao_block);
		movers.vkCmdCopyBuffer(commands, block.buffer, xgpu_vulkan_buffer_handle(movers.proxies), 1, &copy);
	}
	else
		movers.vkCmdFillBuffer(commands, xgpu_vulkan_buffer_handle(movers.proxies), 0, VK_WHOLE_SIZE, 0);
	if (header_dirty)
	{
		movers.vkCmdUpdateBuffer(commands, state, 0, sizeof(header), header);
		memcpy(movers.header_last, header, sizeof(header));
		movers.header_uploaded = 1;
	}
	if (count)
		movers.vkCmdUpdateBuffer(commands, state, (VkDeviceSize)LT2_PROBES_FILL_AT * 4u, count * sizeof(uint32_t),
			movers.fill);
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_outside_kernel(NULL);
	return count;
}

void xgpu_vulkan_lt2_movers_draw(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t groups[3], count;
	int written[2];

	if (!movers.made || !movers.probes)
		return;
	movers.image = xgpu_vulkan_lt2_image(movers.image, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!movers.image)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_MOVERS, movers.image);
	count = lt2_movers_upload(frame);

	/* the grid's probes this frame */
	if (count)
	{
		uint32_t own[4];

		own[0] = count;
		own[1] = movers.grid.generation;
		own[2] = own[3] = 0;
		groups[0] = count;
		groups[1] = groups[2] = 1;
		written[0] = LT2_IMAGE_PROBES;
		written[1] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_MOVERS + 1);
		if (!xgpu_vulkan_lt2_dispatch(frame, "lt2_probes_fill.comp", groups, own, sizeof(own), written, 2))
		{
			lt2_probes_grid_unschedule(&movers.grid, movers.fill, count);
			if (!movers.said_failed)
				host_logf(HOST_LOG_WARN, "vulkan: lt2 movers: the probes' fill not dispatched (no pipeline yet)");
			movers.said_failed = 1;
		}
		else if (!movers.said_fill)
		{
			host_logf(HOST_LOG_INFO, "vulkan: lt2 movers: the probes filled, %u in the first frame", count);
			movers.said_fill = 1;
		}
	}
	if (movers.live && !movers.said_whole && movers.grid.cursor[0] >= LT2_PROBES_PER_CASCADE &&
		movers.grid.cursor[1] >= LT2_PROBES_PER_CASCADE)
	{
		host_logf(HOST_LOG_INFO, "vulkan: lt2 movers: the probe grid whole (%.1f s after the bake)",
			frame->seconds - movers.ready_at);
		movers.said_whole = 1;
	}

	/* each shape's record (the shape decoded once, and its light for the objects' bounce onto the still ground),
	then the objects' still light and their shadows and bounce on the structure's */
	groups[0] = groups[1] = groups[2] = 1;
	written[0] = LT2_WRITES_BUFFER(LT2_BUFFER_OWN_MOVERS);
	(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_movers_shapes.comp", groups, NULL, 0, written, 1);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	written[0] = LT2_IMAGE_MOVERS;
	/* (a scene with no structure the bake takes (no lattice: the menu's sky
	box), so no still light anywhere: an object's is the BSP's default
	lighting, the light the game gives an object with no lightmap under it,
	lt2_movers_main.glsl's. A level's objects, over the void too, have the
	bake's: its lattice is there from the structure's first frame) */
	{
		float defaults[5][4], color[2][3], direction[2][3];

		memset(defaults, 0, sizeof(defaults));
		if (!xgpu_vulkan_lt2_bake_lattice() &&
			xgpu_vulkan_lt_default_lighting(xgpu_vulkan_lt_lights_window(), defaults[0], color, direction))
		{
			defaults[0][3] = 1.0f;
			memcpy(defaults[1], color[0], sizeof(color[0]));
			memcpy(defaults[2], direction[0], sizeof(direction[0]));
			memcpy(defaults[3], color[1], sizeof(color[1]));
			memcpy(defaults[4], direction[1], sizeof(direction[1]));
			if (!movers.said_default)
			{
				host_logf(HOST_LOG_INFO, "vulkan: lt2 movers: no bake: the objects lit by the BSP's default lighting "
					"(ambient %.3f %.3f %.3f; %.3f %.3f %.3f toward %.2f %.2f %.2f; %.3f %.3f %.3f toward %.2f %.2f %.2f)",
					defaults[0][0], defaults[0][1], defaults[0][2], color[0][0], color[0][1], color[0][2],
					direction[0][0], direction[0][1], direction[0][2], color[1][0], color[1][1], color[1][2],
					direction[1][0], direction[1][1], direction[1][2]);
				movers.said_default = 1;
			}
		}
		if (xgpu_vulkan_lt2_dispatch(frame, movers.debug ? "lt2_movers_debug.comp" : "lt2_movers.comp", groups,
			defaults, sizeof(defaults), written, 1))
			frame->movers = movers.image;
	}
	if (movers.proxies_ring_direct)
		movers.proxies_used[movers.proxies_slot] = xgpu_vulkan_serial();
}

void xgpu_vulkan_lt2_movers_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_probes_fill.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_movers_shapes.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_movers.comp");
}
