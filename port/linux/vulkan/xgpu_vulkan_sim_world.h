#ifndef XGPU_VULKAN_SIM_WORLD_H
#define XGPU_VULKAN_SIM_WORLD_H
#include <stdint.h>
#include "xgpu_stream.h"
void xgpu_vulkan_sim_world_set(const struct xgpu_world_rt_sim_agent *agents, uint32_t count);
void xgpu_vulkan_sim_world_clear(void);
uint32_t xgpu_vulkan_sim_world_get(struct xgpu_world_rt_sim_agent *out, uint32_t max_out);
uint32_t xgpu_vulkan_sim_world_generation(void);
#endif
