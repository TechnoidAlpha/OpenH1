/*
HOST_JOLT.C

The ragdolls' physics for the guest (port/linux/src/jolt_host.h,
jolt_imports.list): each host_jolt_ function physics_jolt.h's of the same
name, run in the host (physics_jolt.cpp, on Jolt Physics). The import stubs
have turned the guest's pointer arguments into the host's already; a
ragdoll's bodies hold one more each (its points), turned here.
*/

#include <stdarg.h>
#include <stddef.h>
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "jolt_host.h"
#include "../game/physics_jolt.h"

void jolt_host_log(const char *format, ...);

/* physics_jolt.cpp's log lines, the host's log's */
void jolt_host_log(const char *format, ...)
{
	char line[512];
	va_list arguments;

	va_start(arguments, format);
	vsnprintf(line, sizeof(line), format, arguments);
	va_end(arguments);
	host_log(HOST_LOG_INFO, line);
}

int host_jolt_create(int maximum_bodies, const float *gravity)
{
	return physics_jolt_create(maximum_bodies, gravity);
}

void host_jolt_destroy(void)
{
	physics_jolt_destroy();
}

int host_jolt_exists(void)
{
	return physics_jolt_exists();
}

unsigned int host_jolt_generation(void)
{
	return physics_jolt_generation();
}

void host_jolt_forget_meshes(void)
{
	physics_jolt_forget_meshes();
}

int host_jolt_out_of_memory(void)
{
	return physics_jolt_out_of_memory();
}

void host_jolt_refuse_allocations_after(unsigned int count)
{
	physics_jolt_refuse_allocations_after(count);
}

int host_jolt_add_mesh(const float *vertices, int vertex_count, const int *triangles, int triangle_count)
{
	return physics_jolt_add_mesh(vertices, vertex_count, triangles, triangle_count);
}

int host_jolt_add_moving_mesh(const float *vertices, int vertex_count, const int *triangles, int triangle_count,
	const float *position, const float *rotation)
{
	return physics_jolt_add_moving_mesh(vertices, vertex_count, triangles, triangle_count, position, rotation);
}

int host_jolt_add_moving_hull(const float *points, int point_count, float convex_radius, const float *position,
	const float *rotation)
{
	return physics_jolt_add_moving_hull(points, point_count, convex_radius, position, rotation);
}

void host_jolt_remove_body(int body)
{
	physics_jolt_remove_body(body);
}

void host_jolt_set_enabled(int body, int enabled)
{
	physics_jolt_set_enabled(body, enabled);
}

void host_jolt_move(int body, const float *position, const float *rotation, float dt)
{
	physics_jolt_move(body, position, rotation, dt);
}

void host_jolt_place(int body, const float *position, const float *rotation)
{
	physics_jolt_place(body, position, rotation);
}

void host_jolt_optimize(void)
{
	physics_jolt_optimize();
}

void host_jolt_step(float dt, int collision_steps)
{
	physics_jolt_step(dt, collision_steps);
}

void host_jolt_get_stats(struct physics_jolt_stats *stats)
{
	physics_jolt_get_stats(stats);
}

unsigned int host_jolt_clock_us(void)
{
	return physics_jolt_clock_us();
}

/* (a ragdoll has a body for each joint of a skeleton: physics_jolt.cpp
takes at most this many) */
#define HOST_JOLT_RIG_BODIES_MAXIMUM 64

int host_jolt_rig_create(const struct host_jolt_rig_body *bodies, int count,
	const struct physics_jolt_rig_options *options)
{
	struct physics_jolt_rig_body host_bodies[HOST_JOLT_RIG_BODIES_MAXIMUM];
	int index;

	if (!bodies || count <= 0 || count > HOST_JOLT_RIG_BODIES_MAXIMUM)
		return -1;
	for (index = 0; index < count; index++)
	{
		const struct host_jolt_rig_body *from = &bodies[index];
		struct physics_jolt_rig_body *to = &host_bodies[index];

		to->parent = from->parent;
		to->joint = from->joint;
		memcpy(to->position, from->position, sizeof(to->position));
		memcpy(to->rotation, from->rotation, sizeof(to->rotation));
		memcpy(to->velocity, from->velocity, sizeof(to->velocity));
		memcpy(to->angular_velocity, from->angular_velocity, sizeof(to->angular_velocity));
		to->points = (const float *)host_pointer(from->points);
		to->point_count = to->points ? from->point_count : 0;
		memcpy(to->half, from->half, sizeof(to->half));
		memcpy(to->box_centre, from->box_centre, sizeof(to->box_centre));
		memcpy(to->box_rotation, from->box_rotation, sizeof(to->box_rotation));
		to->mass = from->mass;
		to->friction = from->friction;
		to->restitution = from->restitution;
		to->linear_damping = from->linear_damping;
		to->angular_damping = from->angular_damping;
		memcpy(to->parent_axes, from->parent_axes, sizeof(to->parent_axes));
		memcpy(to->axes, from->axes, sizeof(to->axes));
		memcpy(to->limits, from->limits, sizeof(to->limits));
		to->joint_friction = from->joint_friction;
		to->linear_cast = from->linear_cast;
	}
	return physics_jolt_rig_create(host_bodies, count, options);
}

void host_jolt_rig_destroy(int ragdoll)
{
	physics_jolt_rig_destroy(ragdoll);
}

void host_jolt_rig_get_body(int ragdoll, int body, float *position, float *rotation)
{
	physics_jolt_rig_get_body(ragdoll, body, position, rotation);
}

void host_jolt_rig_get_poses(int ragdoll, float *positions, float *rotations, int count)
{
	physics_jolt_rig_get_poses(ragdoll, positions, rotations, count);
}

void host_jolt_rig_add_velocity(int ragdoll, int body, const float *velocity)
{
	physics_jolt_rig_add_velocity(ragdoll, body, velocity);
}

void host_jolt_rig_add_velocities(int ragdoll, const float *velocities, int count, int uniform)
{
	physics_jolt_rig_add_velocities(ragdoll, velocities, count, uniform);
}

void host_jolt_rig_drive(int ragdoll, int body, const float *position, const float *rotation, float dt, float weight)
{
	physics_jolt_rig_drive(ragdoll, body, position, rotation, dt, weight);
}

void host_jolt_rig_drive_batch(int ragdoll, const float *positions, const float *rotations,
	const float *weights, int count, float dt)
{
	physics_jolt_rig_drive_batch(ragdoll, positions, rotations, weights, count, dt);
}

int host_jolt_rig_active(int ragdoll)
{
	return physics_jolt_rig_active(ragdoll);
}

void host_jolt_rig_set_active(int ragdoll, int active)
{
	physics_jolt_rig_set_active(ragdoll, active);
}
