/*
JOLT_HOST.H

The ragdolls' physics (port/linux/game/ragdolls.c, display.ragdolls), which
the host runs: Jolt Physics (port/third_party/jolt) is C++ and the guest
links no C++ runtime, so physics_jolt.h's C face is built into the 64-bit
host (port/linux/host/physics_jolt.cpp) and the guest reaches it through
these imports (port/linux/host/jolt_imports.list; the guest's side,
port/linux/game/physics_jolt_guest.c; the host's, host_jolt.c). Each is
physics_jolt.h's function of the same name, its arguments as they are.

Only the picture: nothing Jolt computes goes back into the game's state,
so its maths (the host's, not the guest's musl and fused-multiply-add-free
maths) never reaches the simulation.

The one structure that holds a pointer, a ragdoll's body
(physics_jolt_rig_body's points), is the guest's layout here, the pointer a
32-bit guest address, which the host turns into its own.
*/

#ifndef __HALO_JOLT_HOST_H
#define __HALO_JOLT_HOST_H

struct physics_jolt_stats;
struct physics_jolt_rig_options;

/* (a physics_jolt_rig_body as the guest lays it out: points a guest
address) */
struct host_jolt_rig_body
{
	int parent;
	int joint;
	float position[3], rotation[4], velocity[3], angular_velocity[3];
	unsigned int points;
	int point_count;
	float half[3], box_centre[3], box_rotation[4];
	float mass;
	float friction, restitution, linear_damping, angular_damping;
	float parent_axes[6], axes[6];
	float limits[6], joint_friction;
	int linear_cast;
};

int host_jolt_create(int maximum_bodies, const float *gravity);
void host_jolt_destroy(void);
int host_jolt_exists(void);
unsigned int host_jolt_generation(void);
void host_jolt_forget_meshes(void);
int host_jolt_out_of_memory(void);
void host_jolt_refuse_allocations_after(unsigned int count);
int host_jolt_add_mesh(const float *vertices, int vertex_count, const int *triangles, int triangle_count);
int host_jolt_add_moving_mesh(const float *vertices, int vertex_count, const int *triangles, int triangle_count,
	const float *position, const float *rotation);
int host_jolt_add_moving_hull(const float *points, int point_count, float convex_radius, const float *position,
	const float *rotation);
void host_jolt_remove_body(int body);
void host_jolt_set_enabled(int body, int enabled);
void host_jolt_move(int body, const float *position, const float *rotation, float dt);
void host_jolt_place(int body, const float *position, const float *rotation);
void host_jolt_optimize(void);
void host_jolt_step(float dt, int collision_steps);
void host_jolt_get_stats(struct physics_jolt_stats *stats);
unsigned int host_jolt_clock_us(void);
int host_jolt_rig_create(const struct host_jolt_rig_body *bodies, int count,
	const struct physics_jolt_rig_options *options);
void host_jolt_rig_destroy(int ragdoll);
void host_jolt_rig_get_body(int ragdoll, int body, float *position, float *rotation);
void host_jolt_rig_get_poses(int ragdoll, float *positions, float *rotations, int count);
void host_jolt_rig_add_velocity(int ragdoll, int body, const float *velocity);
void host_jolt_rig_add_velocities(int ragdoll, const float *velocities, int count, int uniform);
void host_jolt_rig_drive(int ragdoll, int body, const float *position, const float *rotation, float dt, float weight);
void host_jolt_rig_drive_batch(int ragdoll, const float *positions, const float *rotations,
	const float *weights, int count, float dt);
int host_jolt_rig_active(int ragdoll);
void host_jolt_rig_set_active(int ragdoll, int active);

#endif
