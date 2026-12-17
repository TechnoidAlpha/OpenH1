/*
XGPU_VULKAN_SIM_WORLD.C

Ground-truth per-frame physics agent feed received from Halo's live object
table via XGPU_WORLD_AO_MESH_SIM_AGENTS (up to XGPU_WORLD_RT_SIM_AGENTS = 64
agents: biped feet, vehicle wheels/treads, hover thrusters, vehicle chassis,
blasts, and live projectiles).

Owned by the Vulkan render thread: updated on stream decode and queried by
host simulation subsystems (surface footprints/snow/sand/mud, interactive
water ripples/wakes, volumetric fog turbulence, grass/foliage bending, etc.).
*/

#include "xgpu_vulkan_sim_world.h"

#include <math.h>
#include <stddef.h>
#include <string.h>

static struct
{
	struct xgpu_world_rt_sim_agent agents[XGPU_WORLD_RT_SIM_AGENTS];
	uint32_t count;
	uint32_t generation;
} sim_world;

static float sim_finite(float v, float fallback)
{
	return isfinite(v) ? v : fallback;
}

void xgpu_vulkan_sim_world_set(const struct xgpu_world_rt_sim_agent *agents, uint32_t count)
{
	uint32_t i, out_count = 0u;

	if (!agents || count == 0u)
	{
		sim_world.count = 0u;
		sim_world.generation++;
		return;
	}
	if (count > XGPU_WORLD_RT_SIM_AGENTS)
		count = XGPU_WORLD_RT_SIM_AGENTS;
	for (i = 0u; i < count; i++)
	{
		struct xgpu_world_rt_sim_agent a = agents[i];

		if (!isfinite(a.pos[0]) || !isfinite(a.pos[1]) || !isfinite(a.pos[2]))
			continue;
		a.radius = sim_finite(a.radius, 0.0f);
		if (a.radius < 0.0f)
			a.radius = 0.0f;
		a.vel[0] = sim_finite(a.vel[0], 0.0f);
		a.vel[1] = sim_finite(a.vel[1], 0.0f);
		a.vel[2] = sim_finite(a.vel[2], 0.0f);
		a.strength = sim_finite(a.strength, 0.0f);
		if (a.strength < 0.0f)
			a.strength = 0.0f;
		else if (a.strength > 4.0f)
			a.strength = 4.0f;
		a.height = sim_finite(a.height, 0.0f);
		if (a.height < 0.0f)
			a.height = 0.0f;
		a.param = sim_finite(a.param, 0.0f);
		sim_world.agents[out_count++] = a;
	}
	sim_world.count = out_count;
	sim_world.generation++;
}

void xgpu_vulkan_sim_world_clear(void)
{
	memset(sim_world.agents, 0, sizeof(sim_world.agents));
	sim_world.count = 0u;
	sim_world.generation++;
}

uint32_t xgpu_vulkan_sim_world_get(struct xgpu_world_rt_sim_agent *out, uint32_t max_out)
{
	uint32_t n = sim_world.count;

	if (!out)
		return n;
	if (n > max_out)
		n = max_out;
	if (n > 0u)
		memcpy(out, sim_world.agents, (size_t)n * sizeof(*out));
	return n;
}

uint32_t xgpu_vulkan_sim_world_generation(void)
{
	return sim_world.generation;
}
