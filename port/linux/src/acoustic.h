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
	ACOUSTIC_MATERIALS,
	/* (past the count: the sky's surfaces, of no collision material, and
	invisible ones; in "inhouse" an opening sound leaves by, heard
	elsewhere as stone) */
	ACOUSTIC_OPEN = ACOUSTIC_MATERIALS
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

/* ("inhouse") the wedge at a doorway's edge, found once as the scene is
built (at the edge's middle): its exterior angle n pi, the direction of
the face its angles are measured from (square to the edge) and the one
they grow toward; found 0: no edge there that bends the sound (open, a
flat floor, or more than one solid) */
struct acoustic_wedge
{
	float n, face[3], toward[3];
	int found;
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
	/* each portal's four edges' wedges (acoustic_scene_build): at s = -1
	and +1 (along v), then t = -1 and +1 (along u) */
	struct acoustic_wedge *wedges;
	/* inhouse (survey #13): each triangle's wall thickness (metres), from
	its middle straight in to the solid's far face (acoustic_scene_build);
	0: not known (a sheet, or past ACOUSTIC_THICKNESS_MOST) */
	float *thickness;
	/* (each material's median of them: its typical wall here, 0 none) */
	float thickness_median[ACOUSTIC_MATERIALS];
	/* inhouse (survey #6): every portal's fewest length to every other
	through the portals' centres (acoustic_scene_build, 1 to
	ACOUSTIC_ROUTES_MOST portals): route_distance[open][q * route_portals
	+ p] (open 1: open portals only; 1e30 none), and route_next[open][q *
	route_portals + p] the portal after p on that way to q (q itself at
	the end) */
	float *route_distance[2];
	unsigned short *route_next[2];
	int route_portals;
	/* inhouse (survey #7): each open portal's share a door moving across it
	covers, 0 to 1 (acoustic_scene_build: all 0; the game sets them as its
	doors move; a door at rest across one shuts it, open 0, instead) */
	float *portal_covered;
	/* inhouse (survey #12): each triangle's ground (ACOUSTIC_GROUND_*), the
	scene's ground when it was added (acoustic_scene_set_ground); apart
	from the triangles, so that the bake key is as it was */
	unsigned char *ground;
	int current_ground;
};

/* inhouse (survey #12): the ground's kinds, told apart by how hard air
goes through them (Delany and Bazley's flow resistivity, kPa s / m^2):
hard (stone, metal, wood, ice, water: sent back whole), snow (25), a
forest's floor of leaves (50), dirt and grass (250) and sand (300) */
enum
{
	ACOUSTIC_GROUND_HARD,
	ACOUSTIC_GROUND_SNOW,
	ACOUSTIC_GROUND_LEAVES,
	ACOUSTIC_GROUND_DIRT,
	ACOUSTIC_GROUND_SAND,
	ACOUSTIC_GROUNDS
};
/* the ground the triangles added after this are (hard at first) */
void acoustic_scene_set_ground(struct acoustic_scene *scene, int ground);
/* inhouse (survey #12): a far sound over open ground, as its reflection
off the ground meets it at the ear: the ground under each found straight
down (within ACOUSTIC_GROUND_PROBE metres), the reflection's own ground
under where it bounces. Soft ground's lows meet out of step and dip
(at 1.7 m over grass, about 500 Hz, 8 dB at 40 m); its highs add up at
random. Its effect, decibels, over the level the two would add up to at
random: the low band (125 Hz; at most 0), the high (4 to 8 kHz; at most
0), and the dip's middle (Hz, 100 to 2500) and depth below the low band
(0 to ACOUSTIC_GROUND_DEEPEST), and where it bounces (on the ground). 0:
none (no ground under either, or under the bounce; hard ground's bounce
is S4's own floor reflection, left to it) */
#define ACOUSTIC_GROUND_PROBE 8.0f
#define ACOUSTIC_GROUND_DEEPEST 12.0f
struct acoustic_ground_effect
{
	float low, high, dip_frequency, dip_depth;
	float point[3];
	int ground;
};
int acoustic_ground(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	struct acoustic_ground_effect *effect);
struct acoustic_reflection;
/* (S4's floor reflection off it taken out of reflections, the one
arriving from its bounce: their count) */
int acoustic_ground_floor(const struct acoustic_ground_effect *effect, const float listener[3],
	struct acoustic_reflection *reflections, int count);
/* (its level, dB as above, at frequency over ground at heights hs and hr
(metres), distance apart along it (metres)) */
float acoustic_ground_level(int ground, float source_height, float listener_height, float distance, float frequency);

/* (survey #7: whether portal_covered is heard: the game's leave-out h
clears it, a moving door then open, as before) */
extern int acoustic_doors_on;

/* inhouse (survey #6; the game's leave-out letter q): the portals' ways
worked out once at the level's load, each sound's then the best of its
cluster's portals to the listener's (the same way a search finds, without
it); past this many portals, searched each time */
#define ACOUSTIC_ROUTES_MOST 1024
extern int acoustic_routes_on;
/* inhouse (survey #4; the game's leave-out letter j): a sound in another
room rings the listener's too, through the open doorways between them
(at most ACOUSTIC_CHAIN_MOST of them): each room's reverberant power let
into the next through a doorway of area S out of the room's absorption
area A, S / A (Kuttruff's coupled rooms, the steady state, what comes back
left out). The product along the way round from the source's cluster to
the listener's (a moving door's covered share taken off its doorway), or 0
(none, too many, or a room's area not known: area_of 0); the listener's
room's absorption area over it is the sound's late_area */
#define ACOUSTIC_CHAIN_MOST 3

/* ("inhouse", survey #5) over or round a hill or rock where no doorway
leads: the search's first step and highest point (units), its most
segments traced, and the longest way taken (times the straight way's);
acoustic_edges_on 0 leaves it out */
#define ACOUSTIC_EDGE_STEP 0.25f
#define ACOUSTIC_EDGE_HEIGHT_MOST 16.0f
#define ACOUSTIC_EDGE_SEGMENTS_MOST 64
#define ACOUSTIC_EDGE_DETOUR_MOST 2.0f
extern int acoustic_edges_on;
float acoustic_room_chain_transfer(const struct acoustic_scene *scene, const float source[3], int source_cluster,
	const float listener[3], int listener_cluster, float (*area_of)(int cluster, void *context), void *context);

/* ("inhouse", survey #16) a talker's or a gun's sound duller and quieter
away from where it faces (speech: Chu and Warnock 2002, Monson et al.
2012; a muzzle's blast); kind ACOUSTIC_DIRECTIVITY_*, forward its facing,
toward the unit direction its sound leaves by, metres its distance (none
within ACOUSTIC_DIRECTIVITY_NEAR, the player's own gun among them; all
from twice that): dB to the direct sound's low and high bands */
#define ACOUSTIC_DIRECTIVITY_NONE 0
#define ACOUSTIC_DIRECTIVITY_SPEECH 1
#define ACOUSTIC_DIRECTIVITY_WEAPON 2
#define ACOUSTIC_DIRECTIVITY_NEAR 2.0f
void acoustic_directivity(int kind, const float forward[3], const float toward[3], float metres, float *low,
	float *high);

/* ("inhouse", survey #17) water between: listener_under and source_under
whether each is below a water fog plane (scenario_location_underwater).
On top of the game's own -12 dB with the listener under (every mode,
sound_dsound_xbox.c's direct_path_gain): both under, the highs dulled;
across the surface (either way) muffled through it, 18 dB in all below,
30 above. dB to the direct sound's low and high bands (the room's send
by low across the surface); reflection, each reflection's gain (dB) and
reflection_high its high share's (dB): with the listener under, the air's
walls hardly heard, and across, through the surface as the direct sound */
#define ACOUSTIC_UNDERWATER_HIGH -15.0f
#define ACOUSTIC_ACROSS_LOW -18.0f
#define ACOUSTIC_ACROSS_HIGH -30.0f
#define ACOUSTIC_GAME_UNDERWATER_DIRECT -12.0f
#define ACOUSTIC_UNDERWATER_REFLECTION -12.0f
#define ACOUSTIC_UNDERWATER_REFLECTION_HIGH -14.0f
void acoustic_underwater(int listener_under, int source_under, float *low, float *high, float *room,
	float *reflection, float *reflection_high);

/* ("inhouse", survey #18) bodies the BSP does not hold in the way (the
game's vehicles: spheres, its leave-out letter B): the share of the
source's face (its ACOUSTIC_RAYS points over the disc it shows the
listener) whose rays to the listener pass through one, at most
ACOUSTIC_OCCLUDERS looked at; one holding the source or the listener (its
own vehicle, or the one ridden) in nothing's way. acoustic_occluder_loss:
dB to the direct sound's low and high bands for that share (a car's body
between, as a small barrier: a few dB below, about ten above) */
#define ACOUSTIC_OCCLUDERS 32
#define ACOUSTIC_OCCLUDER_LOW -3.0f
#define ACOUSTIC_OCCLUDER_HIGH -10.0f
struct acoustic_occluder
{
	float centre[3];
	float radius;
};
float acoustic_occluded_share(const struct acoustic_occluder *occluders, int count, const float source[3], float radius,
	const float listener[3]);
void acoustic_occluder_loss(float share, float *low, float *high);
/* inhouse (survey #21; the game's leave-out letter D): the air's turbulence
on a far sound's way: slow fades (a few seconds each, never above its
level: the mixer holds a way's gain at 0 dB), none to
ACOUSTIC_TURBULENCE_FROM metres, their full depth from
ACOUSTIC_TURBULENCE_FULL, half that in still air and all of it in a strong
wind (wind 0 to 1), the LOW / HIGH dB the deepest. The highs more than the
lows. dB to add to the direct
path, at seconds (the game's paced clock), for the sound seed. The rain's
own noise and its masking are left to the game's weather sounds; upwind
shadows are not modelled */
#define ACOUSTIC_TURBULENCE_FROM 30.0f
#define ACOUSTIC_TURBULENCE_FULL 200.0f
#define ACOUSTIC_TURBULENCE_LOW 1.0f
#define ACOUSTIC_TURBULENCE_HIGH 3.0f
void acoustic_turbulence(float metres, float wind, double seconds, unsigned seed, float *low, float *high);
/* the way a reflection leaves the source (towards its wall's point): its
image along arrival (from the listener) at the direct way plus delay's,
the wall the plane halfway between source and image */
void acoustic_reflection_departure(const float source[3], const float listener[3], const float arrival[3],
	float delay, float toward[3]);

/* the open portals' table worked out again (a door opened or shut: on the
thread that finds the ways) */
void acoustic_scene_routes_open(struct acoustic_scene *scene);

/* inhouse (survey #13; the game's leave-out letter k): a wall's
transmission by its thickness. The materials' table is the level's
typical wall of that material (typical: the median of its walls 2 m thick
or less, 32 of them at least; none: no change); a thicker one passes less
by the mass law
(6 dB a doubling), a thinner more, at most 6 dB either way (a BSP's walls
are shells, not solid, so their thickness is only a guide: b40's metal
walls' median is 0.76 m, its glass's 1.9 m, the frames behind). Glass is
changed only as a real pane: a real pane
or sheet (under 5 cm) also passes 3 dB more in the band its coincidence
frequency falls in (12 Hz m / thickness for glass: 6 mm, 2 kHz), and 3 dB
less in its physical reference's (acoustic_thickness_reference: a10's
glass, median 2 cm, is fuller below 800 Hz than the table's 6 mm). The amplitude's factor on the material's
transmission (1: thickness 0, not known) */
#define ACOUSTIC_THICKNESS_MOST 4.0f
extern const float acoustic_thickness_reference[ACOUSTIC_MATERIALS];
float acoustic_thickness_factor(int material, float thickness, float typical, int band);
/* the median thickness of each material's walls (0: none known), and their
count, for the log */
void acoustic_thickness_medians(const struct acoustic_scene *scene, float median[ACOUSTIC_MATERIALS],
	int count[ACOUSTIC_MATERIALS]);
/* (whether acoustic_segment uses it: the game's leave-out k clears it) */
extern int acoustic_thickness_on;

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
	int first_portal; /* the way round's first doorway (from the source's side); -1 none */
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
/* (inhouse: a distant wall, a cliff, a far probe met past
acoustic_reflection_range out to acoustic_echo_range: its point, normal and
material, and the probe's solid angle, which it scatters back as a
Lambertian patch. The far probes are rings near the horizon, where distant
walls stand: ACOUSTIC_FAR_RINGS of ACOUSTIC_FAR_AZIMUTHS) */
#define ACOUSTIC_FAR_RINGS 3
#define ACOUSTIC_FAR_AZIMUTHS 24
#define ACOUSTIC_FAR_PROBES (ACOUSTIC_FAR_RINGS * ACOUSTIC_FAR_AZIMUTHS)
struct acoustic_far_wall
{
	float point[3], normal[3], solid_angle;
	int material;
};
struct acoustic_walls
{
	float listener[3];
	int count;
	struct acoustic_wall walls[ACOUSTIC_WALL_PROBES];
	int far_count;
	struct acoustic_far_wall far[ACOUSTIC_FAR_PROBES];
};
void acoustic_listener_walls(const struct acoustic_scene *scene, const float listener[3], struct acoustic_walls *walls);
int acoustic_early_reflections_from(const struct acoustic_scene *scene, const struct acoustic_walls *walls,
	const float source[3], struct acoustic_reflection *reflections, int maximum);
/* the speed of sound in the scene's units a second (343: metres; the game's
112.5, a world unit 10 feet) and how far the walls are looked for (30) */
extern float acoustic_speed_of_sound;
extern float acoustic_reflection_range;
/* inhouse: how far distant walls (cliffs) are looked for, their echoes
heard (0: none; at most the mixer's longest echo, ACOUSTIC_ECHO_SECONDS) */
extern float acoustic_echo_range;
/* inhouse (survey #19; the game's leave-out letter C): reflections off two
of the listener's walls in turn (the image method's second order), the
ACOUSTIC_SECOND_TRIED likeliest traced, each kept in a weaker one's place;
between parallel walls facing closer than ACOUSTIC_FLUTTER_SPACING (6 m, in
the scene's units) the third too, a,b,a: the flutter's first repeat */
#define ACOUSTIC_IMAGE_ORDER 3
#define ACOUSTIC_SECOND_TRIED 4
#define ACOUSTIC_FLUTTER_SPACING (6.0f * acoustic_speed_of_sound / 343.0f)
extern int acoustic_second_order_on;
/* the scene's up axis (the far probes' horizon): 2, z (the game's), or 1 */
extern int acoustic_up_axis;
#define ACOUSTIC_ECHO_SECONDS 0.58f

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
	/* inhouse: the volume the point sees (cubic metres, the mean of 4/3 pi
	d^3 over the first legs, an escape its whole length) and the room's
	absorption area (square metres, mid band, Eyring's with the air's:
	4 V / mean free path x its loss a bounce), the diffuse field's level
	from it (acoustic_room_diffuse_ratio) */
	float volume, absorption_area;
	/* (acoustic_room_trace) the early decay (seconds, 0 to -10 dB times 6)
	and the clarity (dB, the first 50 ms over the rest) by band; decay is
	then T30 */
	float edt[ACOUSTIC_BANDS], c50[ACOUSTIC_BANDS];
	/* (acoustic_room_trace) the absorption area the energy rained back on
	the point gives (square metres, mid band), escapes lost */
	float heard_area;
	/* inhouse (survey #8): the way the room's energy leaves it, as the point
	sees it: the escaped rays' last legs' directions, each by the energy it
	still had (mid band), their mean (its length how much they agree: 1 all
	one way, 0 none escaped or every way alike) */
	float opening[3];
};
void acoustic_room_estimate(const struct acoustic_scene *scene, const float point[3], int rays, int bounces,
	struct acoustic_room *room);
/* inhouse (survey #3): a cluster's room baked at the level's load, from up
to ACOUSTIC_BAKE_POINTS points on its floors at the ear's height, rays
each (the points used; 0: none); a key for the scene's bake (its walls,
clusters and air, and ACOUSTIC_BAKE_VERSION), for a local cache */
#define ACOUSTIC_BAKE_POINTS 6
#define ACOUSTIC_BAKE_RAYS 2048
#define ACOUSTIC_BAKE_VERSION 2
int acoustic_room_bake(const struct acoustic_scene *scene, int cluster, int rays, int bounces,
	struct acoustic_room *room);
/* (the same from the points given: the game's, its clusters having no box) */
int acoustic_room_bake_at(const struct acoustic_scene *scene, const float (*points)[3], int count, int rays,
	int bounces, struct acoustic_room *room);
unsigned long long acoustic_bake_key(const struct acoustic_scene *scene);
/* inhouse: the room round point as heard at it: rays (at most 1024) of
bounces each from point, their energy rained back on it into a histogram
by band and time; decay its T30, edt and c50 from Schroeder's integral of
it; seed turns the rays (a new one each time, the noise averages out) */
void acoustic_room_trace(const struct acoustic_scene *scene, const float point[3], int rays, int bounces,
	unsigned long seed, struct acoustic_room *room);
/* the room's reverberant energy over a source's direct energy at a
distance (metres; a diffuse field, Q 1): 16 pi r^2 / A */
float acoustic_room_diffuse_ratio(const struct acoustic_room *room, float distance);
/* inhouse (survey #1, the openness gate; the game's leave-out letter o):
how open the listener's place is, from the room's share of escaped bounces
(open, 0 to 1), whether its cluster sees the sky (sky: 1 it does, 0 not, -1
unknown) and whether a weather polyhedron shelters the point (sheltered:
1), as the gate it gives the room's late tail: 0, the tail as it is (a
closed room), to 1, none (open air has no exponential decay, only a few far
echoes). It rises smoothly between ACOUSTIC_OPEN_FROM and ACOUSTIC_OPEN_TO
of openness, so a canyon or a courtyard keeps part of its tail (the
share's own scale: open ground, a floor alone, is 0.67, every ray up gone
at once and every one down after a bounce; a 30 x 20 m yard 8 m deep 0.36;
a closed room 0) */
/* inhouse (survey #8, directional late reverb; the game's leave-out letter
p): the room's tail heard more from where it opens (a room onto the outside
rings out through its opening, Triton's "perceived reverb direction"): the
direction a share of it comes from, its length that share, at most
ACOUSTIC_DIRECTION_MOST (the rest stays diffuse), the room's opening by
its openness (open over ACOUSTIC_OPEN_FROM, 1 at most: full where the gate
begins to quieten the tail; an 18 x 6 x 12 m room open at one end, 0.07,
half of it): a closed room's tail stays all round */
#define ACOUSTIC_DIRECTION_MOST 0.5f
void acoustic_room_tail_direction(const struct acoustic_room *room, float direction[3]);
#define ACOUSTIC_OPEN_FROM 0.15f
#define ACOUSTIC_OPEN_TO 0.6f
float acoustic_room_openness(float open, int sky, int sheltered);
/* the gated tail: its absorption area grown so its level is (1 - gate) of
its amplitude (area 0: none left) and its decay shortened by up to half */
void acoustic_room_open_tail(float gate, float *area, float *decay);
/* a reflection's gain with the gate: an echo later than 80 ms (a far wall's)
up to half as loud again, at most 1 (open space's discrete echoes in place
of the tail) */
float acoustic_room_open_echo(float gate, float delay, float gain);
/* inhouse (survey #2; the game's leave-out letter v): the longest decay
(seconds) a room of this volume (cubic metres) is heard with. Halo's rooms
are bare shells, their furnishing objects the BSP does not hold, and Eyring's
decay of a bare steel room (b40's: 5,800 m3, 3.7 s) is a decay no furnished
room has; the cap is the reverberation time recommended for speech in a
room of that volume, 0.32 lg V - 0.17 (1.0 s at 5,800 m3, 0.6 s at 250 m3,
1.4 s at 100,000 m3), 0.3 s at least. 0 or less: no cap */
float acoustic_room_decay_most(float volume);
/* inhouse (survey #10; the game's leave-out letter f): a room's furnishing,
the props the BSP does not hold (scenery, machines, crates: objects). Each
adds its surface (6 r^2 of its bounding radius r, metres, at most
ACOUSTIC_FURNISH_RADIUS) times ACOUSTIC_FURNISH_ABSORPTION by band to the
room's absorption area (acoustic_furnish_add, square metres). The room is
then heard with it (acoustic_room_furnish): each band's absorption area by
Sabine, 0.161 V / T, grown by the furnishing's, at most doubled, so its
decay and early decay shorten by A / (A + furnishing), its loss a bounce
grows to match (Eyring's), and its absorption areas (the tail's level) take
the mid band's added area */
#define ACOUSTIC_FURNISH_RADIUS 2.0f
extern const float acoustic_furnish_absorption[ACOUSTIC_BANDS];
void acoustic_furnish_add(float radius, float area[ACOUSTIC_BANDS]);
void acoustic_room_furnish(struct acoustic_room *room, const float area[ACOUSTIC_BANDS]);
/* the same by trying every triangle (the tests' reference) */
int acoustic_segment_brute(const struct acoustic_scene *scene, const float from[3], const float to[3]);

/* a ray in four first, the rest only where they disagree (cheaper; 0: all
sixteen); the rays traced so far, for the bench */
extern int acoustic_adaptive_rays;
extern long acoustic_rays_traced;

/* audio.propagation "inhouse" (groundwork for the in-tree engine, on top of
"enhanced"; 0 is "enhanced" as it was):
- the source's points spread evenly over the disc it shows the listener (a
  Vogel sunflower), not over a sphere's surface, whose outline the rays
  crowd: what a pillar hides is graded by the share of the source's face it
  covers;
- the air's absorption by band over the way the sound travels (ISO 9613-1,
  20 C, 50% humidity), the straight line and the way round each their own */
extern int acoustic_inhouse;
/* the air's absorption over a distance in the scene's units, by band (the
amplitude's share left) */
void acoustic_air(float distance, float air[ACOUSTIC_BANDS]);
/* ISO 9613-1, dB a metre (frequency Hz, Celsius, percent humidity) */
float acoustic_air_decibels(float frequency, float celsius, float humidity);
/* inhouse: the map's air (humidity 0: the default, 20 C and 50%) */
void acoustic_set_air(float celsius, float humidity);

/* the path of a sound of radius at source to the listener */
void acoustic_propagate(const struct acoustic_scene *scene, const float source[3], float radius,
	const float listener[3], struct acoustic_path *path);
/* the same, the clusters given (the game's own; -1 none) */
void acoustic_propagate_clusters(const struct acoustic_scene *scene, const float source[3], int source_cluster,
	float radius, const float listener[3], int listener_cluster, struct acoustic_path *path);
/* ("inhouse") the way round's reflected share: the sound of the source's
room that its walls send through the way round's first doorway (the
doorway's area lit by the sound straight from the source, and by the
room's diffuse field, Sabine's S / A of the power, only the part of it
within ACOUSTIC_EARLY_SECONDS of the sound by the room's decay), heard as
the doorway radiates it, a Lambertian opening, into the listener's.
Round a corner of a live corridor the walls carry far more than the
edge does (acoustic_ab corner_energy). What the edge's diffraction
(path->around) does not already carry is one reflection, tap: heard from
the doorway, as late as the way through it is long, so it shares the
voice's early sound as S4's do (as Steam's reflections carry it, not its
direct path). One doorway only; the source's room as
acoustic_room_estimate has it (NULL: none); 1 if there is a tap */
#define ACOUSTIC_EARLY_SECONDS 0.05f
int acoustic_reflected_around(const struct acoustic_scene *scene, const float source[3], const float listener[3],
	const struct acoustic_room *source_room, const struct acoustic_path *path, struct acoustic_reflection *tap);
/* tap among reflections (count of maximum), in the weakest one's place
when they are full and it is weaker */
void acoustic_reflection_add(struct acoustic_reflection *reflections, int *count, int maximum,
	const struct acoustic_reflection *tap);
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
