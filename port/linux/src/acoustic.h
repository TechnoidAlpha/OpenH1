/*
ACOUSTIC.H

audio.propagation "enhanced" (prototype): how a sound reaches the listener
through the level's shape. The scene is the level's collision triangles,
each of a material, in a bounding volume hierarchy, and its clusters joined
by portals. A sound's direct path is heard through what stands in the way
(rays from points over the sound's size: how much is open, and what the
rest passes through, each material its own share by band), and around it
through the portals (the shortest way through the doorways, losing high
frequencies at each bend), from the direction the sound arrives from. Each
voice's result is smoothed over about 100 ms, so it fades as a corner comes
between, and handed to the mixer as levels and a place
(dsound_sdl_stream_set_acoustic).

Units are the game's (a world unit is 10 feet).
*/

#ifndef ACOUSTIC_H
#define ACOUSTIC_H

#define ACOUSTIC_BANDS 3 /* low (to 800 Hz), mid (800 Hz to 4 kHz), high (over 4 kHz) */
#define ACOUSTIC_RAYS 16 /* the rays from over a sound's size to the listener */

enum acoustic_material_index
{
	ACOUSTIC_STONE,
	ACOUSTIC_METAL_THICK,
	ACOUSTIC_METAL_THIN,
	ACOUSTIC_GLASS,
	ACOUSTIC_WOOD,
	ACOUSTIC_MATERIALS
};

struct acoustic_material
{
	const char *name;
	float transmission[ACOUSTIC_BANDS]; /* the share of the sound's amplitude through it, by band */
};

extern const struct acoustic_material acoustic_materials[ACOUSTIC_MATERIALS];

struct acoustic_triangle
{
	float a[3], b[3], c[3];
	float normal[3]; /* outward: its front faces it */
	int material;
};

struct acoustic_node
{
	float minimum[3], maximum[3];
	int first, count; /* a leaf's triangles (order), count > 0 */
	int children[2];
};

struct acoustic_cluster
{
	float minimum[3], maximum[3];
};

/* a rectangle between two clusters: its centre, its two half axes */
struct acoustic_portal
{
	int clusters[2];
	float centre[3], u[3], v[3];
	int open; /* a door shut across it: 0 */
};

struct acoustic_scene
{
	struct acoustic_triangle *triangles;
	int triangle_count, triangle_capacity;
	int *order;
	struct acoustic_node *nodes;
	int node_count;
	struct acoustic_cluster *clusters;
	int cluster_count, cluster_capacity;
	struct acoustic_portal *portals;
	int portal_count, portal_capacity;
	/* each cluster's portals (acoustic_scene_build): cluster n's are
	cluster_portals[cluster_first[n]] to [cluster_first[n + 1] - 1] */
	int *cluster_first, *cluster_portals;
	int adjacency_clusters, adjacency_portals;
};

/* the most portals a way through them crosses (past them, none is found:
the sound is too far round to be heard) */
#define ACOUSTIC_ROUTE_MAXIMUM 32

/* what a sound's path is heard as */
struct acoustic_path
{
	float direct[ACOUSTIC_BANDS]; /* through what stands in the way */
	float around[ACOUSTIC_BANDS]; /* through the portals */
	float gain[ACOUSTIC_BANDS]; /* the two together */
	float open; /* the share of the rays not blocked */
	float arrival[3]; /* the unit direction it is heard from */
	float path_length; /* through the portals; 0 none */
	int portals_crossed;
};

/* a voice's path smoothed (acoustic_smooth) */
struct acoustic_voice
{
	int started;
	float gain[ACOUSTIC_BANDS];
	float arrival[3];
};

/* a triangle facing the way a, b, c turn (anticlockwise seen from its front) */
void acoustic_scene_add_triangle(struct acoustic_scene *scene, const float a[3], const float b[3], const float c[3],
	int material);
void acoustic_scene_add_box(struct acoustic_scene *scene, const float minimum[3], const float maximum[3], int material);
int acoustic_scene_add_cluster(struct acoustic_scene *scene, const float minimum[3], const float maximum[3]);
int acoustic_scene_add_portal(struct acoustic_scene *scene, int first, int second, const float centre[3],
	const float u[3], const float v[3]);
void acoustic_scene_build(struct acoustic_scene *scene);
void acoustic_scene_dispose(struct acoustic_scene *scene);

int acoustic_cluster_of(const struct acoustic_scene *scene, const float point[3]);
/* front faces crossed from one point to another (surfaces entered), and the
share of the amplitude through them by band (transmission, NULL: not
wanted); first_only stops at the first */
int acoustic_segment(const struct acoustic_scene *scene, const float from[3], const float to[3], int first_only,
	float *transmission);
/* the nearest front face from one point towards another: its triangle (-1
none) and how far along (fraction, 0 to 1) */
int acoustic_nearest(const struct acoustic_scene *scene, const float from[3], const float to[3], float *fraction);

/* S4: a first order reflection off a wall near the listener (an image
source checked both ways), as heard after the direct sound */
#define ACOUSTIC_REFLECTIONS 6
struct acoustic_reflection
{
	float arrival[3]; /* the unit direction from the listener to the wall's point, world space */
	float delay; /* seconds after the direct sound */
	float gain[ACOUSTIC_BANDS]; /* of the direct sound's amplitude: the longer way and the wall's reflectance */
};
/* the strongest reflections (at most maximum) of a sound at source; their count */
int acoustic_early_reflections(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	struct acoustic_reflection *reflections, int maximum);
/* the same in two halves: the walls round the listener (found by probes,
the costly half: once for every sound, and again only as the listener
moves), then each sound's reflections off them */
#define ACOUSTIC_WALL_PROBES 32
struct acoustic_wall
{
	float normal[3], offset; /* normal . p = offset */
	int triangle;
};
struct acoustic_walls
{
	float listener[3];
	int count;
	struct acoustic_wall walls[ACOUSTIC_WALL_PROBES];
};
void acoustic_listener_walls(const struct acoustic_scene *scene, const float listener[3], struct acoustic_walls *walls);
int acoustic_early_reflections_from(const struct acoustic_scene *scene, const struct acoustic_walls *walls,
	const float source[3], struct acoustic_reflection *reflections, int maximum);
/* the speed of sound in the scene's units a second (343: metres; the game's
112.5, a world unit 10 feet) and how far the walls are looked for (30) */
extern float acoustic_speed_of_sound;
extern float acoustic_reflection_range;

/* S5: a room's reverberation from a point in it: rays bounced diffusely off
its walls give its mean free path (4 V / S) and the share of the sound its
walls (and its openings) take at each bounce, and so its decay time by band
(Eyring, with the air's absorption). The game's I3DL2 room is shaped by it */
struct acoustic_room
{
	float decay[ACOUSTIC_BANDS]; /* seconds to fall 60 dB */
	float absorption[ACOUSTIC_BANDS]; /* the mean share of the energy a bounce takes */
	float mean_free_path; /* metres */
	float open; /* the share of bounces that escaped */
	int rays;
};
void acoustic_room_estimate(const struct acoustic_scene *scene, const float point[3], int rays, int bounces,
	struct acoustic_room *room);
/* the same by trying every triangle (the tests' reference) */
int acoustic_segment_brute(const struct acoustic_scene *scene, const float from[3], const float to[3]);

/* a ray in four first, the rest only where they disagree (cheaper; 0: all
sixteen); the rays traced so far, for the bench */
extern int acoustic_adaptive_rays;
extern long acoustic_rays_traced;

/* the path of a sound of radius at source to the listener */
void acoustic_propagate(const struct acoustic_scene *scene, const float source[3], float radius,
	const float listener[3], struct acoustic_path *path);
/* the same, the clusters given (the game's own; -1 none) */
void acoustic_propagate_clusters(const struct acoustic_scene *scene, const float source[3], int source_cluster,
	float radius, const float listener[3], int listener_cluster, struct acoustic_path *path);
/* the voice's path smoothed over seconds (about 100 ms to settle), and as the
mixer takes it: the place it is heard from at the true distance, and the
direct, direct high frequency and room levels in millibels */
void acoustic_smooth(struct acoustic_voice *voice, const struct acoustic_path *path, float seconds);
void acoustic_levels(const struct acoustic_voice *voice, const float source[3], const float listener[3],
	long room, float place[3], long *direct, long *direct_hf, long *room_out);

/* the Xbox's own (game_sound.c compute_sound_obstruction and
sound_dsound_xbox.c's I3DL2 source): one ray from the listener, its
obstruction and occlusion, for the comparison */
void acoustic_xbox_obstruction(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	float *obstruction, float *occlusion);

#endif
