/*
PHYSICS_JOLT_GUEST.C

physics_jolt.h's C face for the guest: each function the host's of the
same name (port/linux/src/jolt_host.h, port/linux/host/host_jolt.c), which
runs Jolt Physics in the 64-bit host; the guest links no C++ runtime.

Only the builds with the ragdolls (HALO_PORT_RAGDOLLS, ragdolls.h).
*/

#include "cseries.h"
#include "ragdolls.h"

#ifdef HALO_PORT_RAGDOLLS

#include <stddef.h>

#include "physics_jolt.h"
#include "../src/jolt_host.h" /* (port/linux/host/host_jolt.c) */

/* (a ragdoll's bodies cross as they are: the guest's pointer is the guest
address host_jolt_rig_body holds) */
typedef char physics_jolt_rig_body_size_check[
	sizeof(struct physics_jolt_rig_body) == sizeof(struct host_jolt_rig_body) ? 1 : -1];
typedef char physics_jolt_rig_body_points_check[
	offsetof(struct physics_jolt_rig_body, points) == offsetof(struct host_jolt_rig_body, points) &&
	offsetof(struct physics_jolt_rig_body, linear_cast) == offsetof(struct host_jolt_rig_body, linear_cast) &&
	sizeof(float const *) == sizeof(unsigned int) ? 1 : -1];

int physics_jolt_create(int maximum_bodies, float const gravity[3])
{
	return host_jolt_create(maximum_bodies, gravity);
}

void physics_jolt_destroy(void)
{
	host_jolt_destroy();
}

int physics_jolt_exists(void)
{
	return host_jolt_exists();
}

unsigned int physics_jolt_generation(void)
{
	return host_jolt_generation();
}

void physics_jolt_forget_meshes(void)
{
	host_jolt_forget_meshes();
}

int physics_jolt_out_of_memory(void)
{
	return host_jolt_out_of_memory();
}

void physics_jolt_refuse_allocations_after(unsigned int count)
{
	host_jolt_refuse_allocations_after(count);
}

int physics_jolt_add_mesh(float const *vertices, int vertex_count, int const *triangles, int triangle_count)
{
	return host_jolt_add_mesh(vertices, vertex_count, triangles, triangle_count);
}

int physics_jolt_add_moving_mesh(float const *vertices, int vertex_count, int const *triangles, int triangle_count,
	float const position[3], float const rotation[4])
{
	return host_jolt_add_moving_mesh(vertices, vertex_count, triangles, triangle_count, position, rotation);
}

int physics_jolt_add_moving_hull(float const *points, int point_count, float convex_radius,
	float const position[3], float const rotation[4])
{
	return host_jolt_add_moving_hull(points, point_count, convex_radius, position, rotation);
}

void physics_jolt_remove_body(int body)
{
	host_jolt_remove_body(body);
}

void physics_jolt_set_enabled(int body, int enabled)
{
	host_jolt_set_enabled(body, enabled);
}

void physics_jolt_move(int body, float const position[3], float const rotation[4], float dt)
{
	host_jolt_move(body, position, rotation, dt);
}

void physics_jolt_place(int body, float const position[3], float const rotation[4])
{
	host_jolt_place(body, position, rotation);
}

void physics_jolt_optimize(void)
{
	host_jolt_optimize();
}

void physics_jolt_step(float dt, int collision_steps)
{
	host_jolt_step(dt, collision_steps);
}

void physics_jolt_get_stats(struct physics_jolt_stats *stats)
{
	host_jolt_get_stats(stats);
}

unsigned int physics_jolt_clock_us(void)
{
	return host_jolt_clock_us();
}

int physics_jolt_rig_create(struct physics_jolt_rig_body const *bodies, int count,
	struct physics_jolt_rig_options const *options)
{
	return host_jolt_rig_create((struct host_jolt_rig_body const *)bodies, count, options);
}

void physics_jolt_rig_destroy(int ragdoll)
{
	host_jolt_rig_destroy(ragdoll);
}

void physics_jolt_rig_get_body(int ragdoll, int body, float position[3], float rotation[4])
{
	host_jolt_rig_get_body(ragdoll, body, position, rotation);
}

void physics_jolt_rig_get_poses(int ragdoll, float *positions, float *rotations, int count)
{
	host_jolt_rig_get_poses(ragdoll, positions, rotations, count);
}

void physics_jolt_rig_add_velocity(int ragdoll, int body, float const velocity[3])
{
	host_jolt_rig_add_velocity(ragdoll, body, velocity);
}

void physics_jolt_rig_add_velocities(int ragdoll, float const *velocities, int count, int uniform)
{
	host_jolt_rig_add_velocities(ragdoll, velocities, count, uniform);
}

void physics_jolt_rig_drive(int ragdoll, int body, float const position[3], float const rotation[4], float dt,
	float weight)
{
	host_jolt_rig_drive(ragdoll, body, position, rotation, dt, weight);
}

void physics_jolt_rig_drive_batch(int ragdoll, float const *positions, float const *rotations,
	float const *weights, int count, float dt)
{
	host_jolt_rig_drive_batch(ragdoll, positions, rotations, weights, count, dt);
}

int physics_jolt_rig_active(int ragdoll)
{
	return host_jolt_rig_active(ragdoll);
}

void physics_jolt_rig_set_active(int ragdoll, int active)
{
	host_jolt_rig_set_active(ragdoll, active);
}

#endif
