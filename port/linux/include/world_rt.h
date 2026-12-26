/*
WORLD_RT.H

display.ambient_occlusion "ray_traced" (docs/world-ao.md, "Hardware ray
queries", #602): the scene the GPU's ray queries trace the occlusion's rays
through, as the backend builds its acceleration structures of it. The
meshes: the loaded structure BSP's collision geometry, and each object
definition's nodes' collision geometry (the first permutation's, in the
node's space), a mesh for each node that has some, or for an item with
none (a grenade, a weapon or equipment on the ground) its model's render
mesh as drawn, else a box about its bounding sphere; made as they are
first drawn
and kept until the map unloads (the backend's bottom-level structures,
built once). The instances: each frame, the structure (which stops a ray
and occludes nothing: the lightmaps and the field hold its occlusion) and
each dynamic object's meshes on its nodes as drawn (the top-level
structure, built again each frame). Not the static scenery the field and
its pages hold, nor a held weapon (world_proxies_source.h's instances).

Render-only: nothing here is read by the simulation, sent between machines
or saved. world_rt.c is the scene (its arithmetic testable alone:
tools/harness/tests/world_rt.c); what it reads of the game is
world_rt_source_* (port/linux/game/world_rt_game.c) and
world_proxies_source.h's instances and nodes.
*/

#ifndef WORLD_RT_H
#define WORLD_RT_H

struct world_proxies_frame;

/* ---------- constants */

enum
{
	/* the most meshes and instances (xgpu_stream.h's
	XGPU_STREAM_WORLD_AO_MESHES less the none, _INSTANCES_MAXIMUM) */
	WORLD_RT_MESHES = 4095,
	WORLD_RT_INSTANCES = 4096,
	/* the most nodes of a definition taken (world_proxies_source.h's) */
	WORLD_RT_NODES = 64,
	/* the most collision permutations of a node taken
	(world_proxies_source.h's) */
	WORLD_RT_PERMUTATIONS = 4,
	/* the most triangles of a mesh (XGPU_STREAM_WORLD_AO_MESH_TRIANGLES) */
	WORLD_RT_MESH_TRIANGLES = 1 << 20,
	/* an instance's kind (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_*) */
	WORLD_RT_STRUCTURE = 1,
	WORLD_RT_OBJECT = 2,
	/* (as drawn) the first-person weapon and hands (their own
	mask: no world ray meets them), and the local player's own body in
	first person (its own: it casts shadows, and nothing else sees it) */
	WORLD_RT_FIRST_PERSON = 4,
	WORLD_RT_PLAYER = 8,
	/* (no longer given: every object casts lt2's traced sun shadow, its
	definition's "does not cast shadow" or not; world_rt.c) an object that
	casts no shadow's mask, which every ray took but the sun's */
	WORLD_RT_SHADOWLESS = 16,
	/* (with the ray-traced lighting) an object's additive parts, the light
	tree's emitters alone (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_GLOW: no ray
	meets them), lit by the frame's glows (halo_world_rt_glows) */
	WORLD_RT_GLOW = 32,
	/* fully active-camouflaged skinned object: posed by GPU skinning so
	active-camo refraction renders the canonical refined mesh, while kept
	out of opaque TLAS and opaque VisBuf (xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_CAMO) */
	WORLD_RT_CAMO = 64,
	/* (a GLOW instance's pad) the structure's own additive surfaces (its
	glows), still: lt2's bake lights them, not the objects' glow lights
	(xgpu_stream.h's XGPU_WORLD_AO_INSTANCE_STILL_GLOW) */
	WORLD_RT_INSTANCE_STILL_GLOW = 1 << 30,
	/* the most glows a frame (xgpu_stream.h's XGPU_WORLD_RT_GLOWS) */
	WORLD_RT_GLOWS = 1024,
	/* the first-person models' owners (the skinned structures' keys: not
	their unit's, whose body has its own) */
	WORLD_RT_FIRST_PERSON_OWNER = 0xFFFFF0,
	/* the structure's render surfaces by their shader
	(world_rt_source_structure_mesh): opaque (shader_environment), traced
	as drawn; alpha-tested (shader_environment's flag: grates, fences,
	foliage cards; and the transparent shaders drawn as cutouts), traced as a second geometry whose rays
	test the alpha map's alpha (docs/rt-plan/1-geometry.md, stage 3); and
	transparent (water, glass and the other transparent shaders): those that
	let less than all light through (world_rt_source_structure_mesh's
	transmission, WORLD_RT_TRANSMISSION_*) after the alpha-tested ones in
	that second geometry, a ray passing them, never stopping (its light
	tinted by them); the rest left out */
	WORLD_RT_SURFACES_OPAQUE = 0,
	WORLD_RT_SURFACES_ALPHA_TESTED = 1,
	WORLD_RT_SURFACES_TRANSPARENT = 2,
	/* (an object's glows alone: its additive transparent parts,
	world_rt_source_model_glows) */
	WORLD_RT_SURFACES_ADDITIVE = 3,
	/* a material's maps (struct world_rt_source_material's maps) */
	WORLD_RT_MAP_BASE = 0,
	WORLD_RT_MAP_DETAIL,
	WORLD_RT_MAP_MULTIPURPOSE,
	WORLD_RT_MAP_BUMP,
	WORLD_RT_MAP_LIGHTMAP,
	WORLD_RT_MAPS,
	/* the skinned objects posed a frame at most (xgpu_stream.h's
	XGPU_WORLD_RT_POSES) */
	WORLD_RT_POSES = 512,
	/* the materials and textures' slots of a map (xgpu_stream.h's
	XGPU_WORLD_RT_MATERIALS, _TEXTURES: slot 0 none; guest map textures cap at
	WORLD_RT_GUEST_TEXTURES so host-managed Track 4 bindless textures own
	[640..1023] without colliding with guest slots [1..639]) */
	WORLD_RT_MATERIALS = 4096,
	WORLD_RT_TEXTURES = 1024,
	WORLD_RT_GUEST_TEXTURES = 640,
	/* a model's details (world_rt_source_detail's: its levels, models.c's
	NUMBER_OF_DETAIL_LEVELS_PER_MODEL, by model_detail.h's three rules, by
	the choices of permutations its objects use, at most
	WORLD_RT_DETAIL_PERMUTATIONS: more taken as every region's first) */
	WORLD_RT_DETAIL_PERMUTATIONS = 64,
	WORLD_RT_DETAILS = 5 * 3 * WORLD_RT_DETAIL_PERMUTATIONS,
	/* a material's flags (xgpu_stream.h's XGPU_WORLD_RT_MATERIAL_*) */
	WORLD_RT_MATERIAL_ALPHA_TESTED = 1,
	WORLD_RT_MATERIAL_TWO_SIDED = 2,
	WORLD_RT_MATERIAL_TRANSPARENT = 4,
	/* a traced transparent material's transmission (struct
	world_rt_source_material's transmission; xgpu_stream.h's
	XGPU_WORLD_RT_TRANSMISSION_*): how much light it lets through, its
	framebuffer blend's factor on what is behind it as the game draws it,
	read from its alpha map's texel (its alpha_map's map, at alpha_scale;
	none: white): RGB a colour by bytes of 1/WORLD_RT_TRANSMISSION_SCALE (R
	low: 0 to 2, a double multiply's twice its colour), times the texel's
	colour (_COLOUR), or 1 less the texel's alpha (_ALPHA, the colour
	unused), the mode in the top byte (0: no transmission, not traced) */
	WORLD_RT_TRANSMISSION_COLOUR = 1,
	WORLD_RT_TRANSMISSION_ALPHA = 2,
	/* (a breakable pane's flying shard: its map Halo's sprite of it, clear
	where the texel's alpha is at most the material's alpha cutoff, else the
	colour alone, untextured) */
	WORLD_RT_TRANSMISSION_SHAPE = 3,
	WORLD_RT_TRANSMISSION_MODE_SHIFT = 24,
	/* (its reflection: xgpu_stream.h's XGPU_WORLD_RT_MATERIAL_MASK_*,
	_REFLECTION_*) */
	WORLD_RT_MATERIAL_MASK_BUMP = 0x100,
	WORLD_RT_MATERIAL_MASK_MULTIPURPOSE = 0x200,
	WORLD_RT_MATERIAL_REFLECTION_PERPENDICULAR_SHIFT = 16,
	WORLD_RT_MATERIAL_REFLECTION_PARALLEL_SHIFT = 24,
	WORLD_RT_MATERIAL_ROUGHNESS_SHIFT = 10,
	WORLD_RT_MATERIAL_ROUGHNESS_MASK = 0x1f,
	/* the scene as drawn's memory (world_rt.c's budget): a triangle's
	bytes, estimated (its share of a bottom-level structure, about 160
	before compaction on RADV, with its corners, material and vertices'
	attributes in the hit table), and the budget where the backend gives
	none (MB) */
	WORLD_RT_TRIANGLE_BYTES = 200,
	WORLD_RT_BUDGET_DEFAULT = 128,
};

/* the half side of an item's box with no collision geometry, a share of
its bounding radius (a cube of that radius's sphere's volume would be
0.81; the shapes are smaller than their spheres), and the largest such
item's bounding radius (world units). Anything else with none has no mesh:
an emitter's, a wire's or the sky's ring's sphere is not its shape */
#define WORLD_RT_BOX_SHARE 0.6f
#define WORLD_RT_BOX_LARGEST 1.0f
/* (a transmission's colour bytes' unit: 254 is 2, a double multiply's
twice white) */
#define WORLD_RT_TRANSMISSION_SCALE 127.0f

/* ---------- structures */

/* a render mesh's vertex as the game has it (world_rt_source_*_mesh): its
position (the mesh's space), normal, tangent and binormal, its base map's
coordinates, its lightmap's (the level's, two shorts of 1/32767), and its
nodes and the first's weight (a model's) */
/* (incident: a structure vertex's lightmap vertex's incident radiosity
vector, world space, as the lightmap pass's vertex shader reads it: its
direction the light's dominant one, its length squared how much of the
light comes from it; 0 none) */
struct world_rt_source_vertex
{
	float position[3], normal[3], tangent[3], binormal[3], uv[2];
	float incident[3];
	short lightmap_uv[2];
	short nodes[2];
	float weight;
};

/* a map of a material: a bitmap's tag index and its bitmap (NONE none) */
struct world_rt_source_map
{
	long bitmap;
	short index;
};

/* a render mesh's material as the game has it: its shader (its tag index)
and type, its flags (xgpu_stream.h's XGPU_WORLD_RT_MATERIAL_*), its alpha
test's cutoff, which of its maps that tests (WORLD_RT_MAP_*: -1 none) at
what scale of the coordinates, its detail map's scale, its maps, its mods'
material maps (xgpu_images.h: 0 none) */
struct world_rt_source_material
{
	long shader;
	unsigned long kind, flags;
	float alpha_cutoff;
	int alpha_map;
	float alpha_scale[2], detail_scale;
	struct world_rt_source_map maps[WORLD_RT_MAPS];
	unsigned int normal_image, orm_image;
	/* (the structure's) its structure material's permutation, the
	bitmap of each map's group its draws take (0 a model's) */
	short permutation;
	/* its self-illumination's colour (RGBA8, R low; 0 none: a model's) */
	unsigned int self_illumination;
	/* (a model's part) the region of the model it is in, its first
	permutation's (-1: none, the structure's) */
	short region;
	/* (an environment shader on a model: drawn by its own one-pass
	combiners, rasterizer_xbox_models.c's, so evaluated as a model's draw
	is) */
	short as_model;
	/* (a transparent one's) how much light it lets through
	(WORLD_RT_TRANSMISSION_*; 0: all of it, or none the scene can read: not
	traced) */
	unsigned int transmission;
};

/* a part of a model's render mesh (world_rt_source_model_mesh): its vertex
buffer's mirror ID (halo_world_rt_vb_id: 0 none), its first vertex in the
concatenated mesh, and its vertex count */
struct world_rt_source_part
{
	unsigned int vb_id;
	unsigned int first_vertex;
	unsigned int vertex_count;
};

/* a render mesh as the game has it: its counts (the first opaque_count
triangles opaque, the rest alpha-tested; left_out the transparent ones not
in it), and where the arrays are given (room for the counts a call without
them gave) its vertices, triangles' corners and materials (of its own
materials, below) */
struct world_rt_source_mesh
{
	long vertex_count, triangle_count, opaque_count, material_count, left_out;
	struct world_rt_source_vertex *vertices;
	unsigned long (*triangles)[3];
	unsigned short *triangle_materials;
	struct world_rt_source_material *materials;
	long part_count;
	struct world_rt_source_part *parts;
};

/* a mesh as drawn as the renderer takes it (halo_world_rt_mesh; as
xgpu_stream.h's struct xgpu_world_rt_mesh, _vertex, _material, laid out
alike): the header, then the positions, corners, vertices, triangles'
materials (two bytes each, padded to four) and the materials named first;
for rigid per-node model uploads whose header->pad[3] sets
WORLD_RT_MESH_META_FLAG_RIGID_EXT, a versioned struct world_rt_rigid_ext
follows immediately after the materials */
#define WORLD_RT_MESH_META_MAGIC              0x5732u
#define WORLD_RT_MESH_META_FLAG_FP            (1u << 16)
#define WORLD_RT_MESH_META_FLAG_RIGID_EXT     (1u << 17)

#define WORLD_RT_RIGID_EXT_MAGIC              0x52544E31u /* "RTN1" */
#define WORLD_RT_RIGID_EXT_VERSION            1u
#define WORLD_RT_RIGID_EXT_HAS_NODE_FROM_BIND (1u << 0)

struct world_rt_mesh_header
{
	unsigned int vertex_count, triangle_count, opaque_count, material_count;
	unsigned int pad[4];
};
struct world_rt_rigid_ext
{
	unsigned int magic;
	unsigned int version;
	unsigned int byte_length;
	unsigned int flags;
	float node_from_bind[12];
};
struct world_rt_vertex
{
	float uv[2];
	unsigned int normal, tangent, lightmap_uv, flags;
};
struct world_rt_material
{
	unsigned int index, kind, flags;
	float alpha_cutoff;
	unsigned int alpha_map;
	float alpha_scale[2];
	unsigned int base_map, detail_map;
	float detail_scale;
	unsigned int multipurpose_map, bump_map, normal_map, orm_map, lightmap;
	unsigned int self_illumination;
};

/* a material's evaluation and its animated values this frame
(halo_world_rt_material_evals, _frame; as xgpu_stream.h's struct
xgpu_world_rt_material_eval and _frame: ~/dev/rt2-material-pass.md) */
#define WORLD_RT_EVAL_MAPS 8
struct world_rt_material_eval
{
	unsigned int index, class_bits;
	unsigned int slots[WORLD_RT_EVAL_MAPS];
	float detail_scale[6];
	float bump_scale[2];
	float illumination_scale;
	unsigned int material_color, plasma_on, plasma_off;
	unsigned int reflection_perpendicular, reflection_parallel;
	float specular_brightness, lightmap_brightness_scale;
	unsigned int specular_perpendicular, specular_parallel;
	/* (xgpu_stream.h's: the shader's intensity, its radiosity) */
	float intensity[3], radiosity_power;
};
/* (pad: the still values, xgpu_stream.h's _material_frame's) */
#define WORLD_RT_FRAME_STILL 0xFF000000u
struct world_rt_material_frame
{
	unsigned int index;
	float offset[2];
	unsigned int primary, secondary, plasma;
	unsigned int pad[2];
};
/* ... as the game has it: the record but its slots, its maps in their place
(each the bitmap the draw binds: its group's bitmap of the permutation, or
the game's default texture's where the shader names none or one of
another type) */
struct world_rt_source_eval
{
	struct world_rt_material_eval record;
	struct world_rt_source_map maps[WORLD_RT_EVAL_MAPS];
};

/* an additive part's glow this frame (halo_world_rt_glows; as
xgpu_stream.h's struct xgpu_world_rt_glow): its GLOW instance's index among
the frame's, its material's, its draw's combiners, maps and constants */
struct world_rt_glow
{
	unsigned int instance, material;
	unsigned int combiner_count, final_abcd, final_efg;
	unsigned int map_count, map_flags;
	float fade;
	unsigned int rgb_inputs[8], rgb_outputs[8], alpha_inputs[8], alpha_outputs[8];
	unsigned int c0[8], c1[8];
	unsigned int slots[4];
	float transforms[4][2][4];
	unsigned int pad[4];
};

/* a skinned object's pose this frame (halo_world_rt_poses; as
xgpu_stream.h's struct xgpu_world_rt_pose): its definition's skinned mesh,
its owner, its nodes, its key (the object's datum handle, whose skinned
structure the backend keeps: an owner may be 0, the baked scenery's), and
each node's
skinning transform, the model's space (the default pose) into the object's
first node's space (the instance's) */
struct world_rt_pose
{
	unsigned int mesh, owner, node_count, key;
	float transforms[WORLD_RT_NODES][3][4];
};

/* ---------- prototypes (port/linux/game/world_rt.c) */

/* each frame, from its first window (world_ao.c, with "ray_traced"): the
meshes made that the frame's objects need first, and its instances handed
to the renderer (halo_world_ao_mesh, _instances); frame the frame's number,
once a frame */
void world_rt_frame(unsigned long frame);
/* the map unloaded (or the setting turned off): every mesh let go of */
void world_rt_map_unloaded(void);
/* the material pass: whether it is on (the ray-traced lighting's, where
the scene has evaluated materials); a draw's shader (its definition's
address) as its tag's index (NONE none); and the draw's material by that
index, its permutation and whether it is an environment shader drawn on a
model: its index among the scene's plus one, 0 none (and 0 with the pass
off), its evaluation sent first (d3d8_device.c's
halo_world_rt_material_draw, and a record's playback) */
int world_rt_material_pass_on(void);
long world_rt_material_shader(void const *shader);
unsigned long world_rt_material_named(long shader, short permutation, int as_model);
/* whether the last frame's scene held the object (a datum handle) with
meshes of its own (not the structure's, not an item's box): a ray meets its
shape, so the light-transport pass's sun shadow is cast by it */
int world_rt_object_traced(long object_index);
/* (display.ray_traced_lighting) whether the last frame's scene lights by
the object's own glow (a datum handle): a self-illuminated part of it that
glows now, the light tree's emitter (rigid or skinned; not a light fixture
lit live, whose glow's light is its spot), or an additive part of it (its
GLOW instance's emitters) */
int world_rt_object_glows(long object_index);
/* (display.ray_traced_lighting) the last frame's object lamps: none (an
object's glow, its self-illuminated parts and its additive ones, is the
light tree's), the list lt_lights.c's glowing particles join; their count */
long world_rt_lamps(float const (**corners)[9], float const (**radiance)[3], unsigned long const **owners);
/* the frame's lamps' sides, in world_rt_lamps' order: 1, or 2 where it glows
toward both (an additive part drawn from both sides) in the low bits (& 3),
and WORLD_RT_LAMP_ADDITIVE an additive part's (a glow drawn over its object);
NULL none */
#define WORLD_RT_LAMP_ADDITIVE 4
unsigned char const *world_rt_lamp_sides(void);

/* an object's owner among the instances (its datum index plus one; 0 none,
-1 an object index), which a pixel of its own leaves out */
unsigned long world_rt_owner(long object_index);
/* a light's gel (its tag's gel map, a bitmap group: its first bitmap, a
cube map) in a texture slot of the ray-traced scene's, sent at once where it
is new, so the light pass projects it as the game's gel pass does (0: none,
or no slot is left) */
unsigned int world_rt_gel_slot(long bitmap_group);
/* the first-person weapon's and hands' owner, as a ray-traced lighting
pixel's receiver: none of the instances' (an object's datum index is far
below 0xFFFE, the game's object pool's), nor the structure's 0, and the
same in the low 16 bits the denoiser's guides keep (the old light pass's
RECEIVER_FIRST_PERSON: its pixels are found by the weapon's own projection
and lit from the eye) */
#define WORLD_RT_OWNER_FIRST_PERSON 0xFFFFul
/* a mesh's triangles (nine floats each) turned to face out: each wound
counterclockwise seen from outside, by the sign of the volume they hold
(none flipped where it is under least, an open or flat mesh's); returns
that volume, after */
float world_rt_orient(float *triangles, long count, float least);
/* the box from -1 to 1 along each axis, its 12 triangles facing out */
void world_rt_box(float triangles[12 * 9]);
/* a node's frame as an instance's transform (a row-major 3x4 whose
columns are its axes, scaled, then its position) */
void world_rt_transform(struct world_proxies_frame const *frame, float transform[3][4]);
/* ... and the box's about a bounding sphere in that node's space (centre,
radius): its axes the frame's times radius * WORLD_RT_BOX_SHARE */
void world_rt_box_transform(struct world_proxies_frame const *frame, float const sphere[4], float transform[3][4]);
/* a unit vector as two snorm16s of its octahedral map (x low) */
unsigned long world_rt_octahedral(float const vector[3]);
/* a model triangle's node: its corners' major nodes' (two corners', else
the first's) */
int world_rt_triangle_node(struct world_rt_source_vertex const *a, struct world_rt_source_vertex const *b,
	struct world_rt_source_vertex const *c);
/* a row-major 3x4 transform's inverse (an affine one's: FALSE where it has
none), and two composed (out = a b: b first; out may be neither) */
int world_rt_inverse(float const in[3][4], float out[3][4]);
void world_rt_compose(float const a[3][4], float const b[3][4], float out[3][4]);
/* whether a model's vertices blend two nodes (its joints are skinned: a
vertex's weight of its first node well within 0 and 1, its nodes two) */
int world_rt_blended(struct world_rt_source_vertex const *vertices, long count);
/* a triangle's corners turned to face as its vertices' normals do
(counterclockwise seen from where they point) */
void world_rt_face_out(struct world_rt_source_vertex const *vertices, unsigned long triangle[3]);

/* ---------- what the scene reads of the game (port/linux/game/world_rt_game.c) */

/* the loaded structure BSP's index (-1 none), and how many BSPs the
scenario has (0 none) */
short world_rt_source_bsp(void);
short world_rt_source_bsp_count(void);
/* its collision geometry's triangles, world space (nine floats each, into
triangles: NULL for the count alone, at most maximum): how many (0 none) */
long world_rt_source_structure(short bsp_index, float *triangles, long maximum);
/* its render mesh, world space: its lightmaps' materials' surfaces (no
invisible clip: nothing draws it, so the render geometry has none), the
opaque ones first, then the alpha-tested, then the transparent ones that
let less than all light through (their transmission; left_out counts the
other transparent ones); each of its materials its own. Its counts, then
(arrays given) its data; its triangles (0 none) */
long world_rt_source_structure_mesh(short bsp_index, struct world_rt_source_mesh *mesh);
/* the same with every transparent surface after (their materials and
triangles last: lt_emitters.c's glowing surfaces) */
long world_rt_source_structure_mesh_all(short bsp_index, struct world_rt_source_mesh *mesh);
/* its breakable panes (the glass a shot breaks: structure_bsp's breakable
surfaces, each one's materials), which world_rt_source_structure_mesh
leaves out: how many (0 none), a pane's render mesh as that function makes
the structure's (0: none, or one with nothing traced), and whether a pane
is whole now (breakable_surface_extant: a broken one leaves the scene) */
short world_rt_source_pane_count(short bsp_index);
long world_rt_source_pane_mesh(short bsp_index, short pane, struct world_rt_source_mesh *mesh);
int world_rt_source_pane_whole(short pane);
/* the breakable panes' shards flying now: the game's particles of a
material's breakable surface effect, not on an object, each its sprite as
the game draws it (render_particles.c, render_sprite.c's build_sprite: its
sequence's frame's sprite on its bitmap, at the particle's place, its
orientation's basis, spin, mirroring and size): its sprite (its bitmap
group's tag, the bitmap in it, its bounds in the bitmap's coordinates u0,
u1, v0, v1 and registration point) and the sprite's corners' place in the
world (position plus x times axes[0] plus y times axes[1], x and y the
sprite's own: build_sprite's offset_x, offset_y); how many, at most most */
struct world_rt_shard_sprite
{
	long bitmap;
	short bitmap_index;
	float bounds[4], registration[2];
};
struct world_rt_shard
{
	struct world_rt_shard_sprite sprite;
	float position[3], axes[2][3];
};
long world_rt_source_shards(struct world_rt_shard *shards, long most);
/* a pane's middle (breakable_surfaces' centroid; 0: none), and a shard's
mesh of it: the sprite's quad (its corners at build_sprite's offsets in the
plane z 0, its coordinates the sprite's), of the pane's glass with the
sprite its shape (WORLD_RT_TRANSMISSION_SHAPE: 0 none) */
int world_rt_source_pane_centre(short bsp_index, short pane, float centre[3]);
long world_rt_source_shard_mesh(short bsp_index, short pane, struct world_rt_shard_sprite const *sprite,
	struct world_rt_source_mesh *mesh);
/* whether a particle definition is a breakable surface's shard (its
particles world_rt_source_shards') */
int world_rt_source_shard_particle(long definition_index);
/* ejected bullet/shell casings traced as 3D metallic meshes in PT mode
(world_rt_casings_add): the four retail particle definitions (AR 7.62mm,
Pistol .50 AE, Shotgun 8-gauge crimson/brass, Warthog .50 BMG) */
enum
{
	WORLD_RT_CASING_NONE = 0,
	WORLD_RT_CASING_AR = 1,
	WORLD_RT_CASING_PISTOL = 2,
	WORLD_RT_CASING_SHOTGUN = 3,
	WORLD_RT_CASING_WARTHOG = 4,
	WORLD_RT_CASING_KINDS = 4
};
struct world_rt_casing
{
	long definition_index;
	float position[3];
	float direction[3];
	float rotation;
	float radius;
	float age;
	unsigned int seed;
	short kind;
	short at_rest;
};
int world_rt_source_casing_kind(long definition_index);
long world_rt_source_casings(struct world_rt_casing *casings, long most);
/* the same's transparent surfaces the scene leaves out alone (those that
let all light through: the additive ones, b40's energy column; world_rt.c's
structure glows) */
long world_rt_source_structure_glows(short bsp_index, struct world_rt_source_mesh *mesh);
/* the detail a definition's model is drawn at (an object's, at its size on
the screen; object_index -1 a view model's, the first-person weapon's or
hands'), as render_model chooses it (models.c, display.model_detail's
rules): its level plus the levels' count times the rules, the first such
that draws the same geometry in every region, plus the levels' and rules'
count times the index of the object's choice of permutations among its
definition's (world_rt_source_permutations_gather; the first that draws the
same; 0 for a definition without a model) */
short world_rt_source_detail(long definition, long object_index);
/* an object's detail as world_rt_source_detail gives it, at its most
detailed, whatever its size on the screen: lt2's still world's (world_rt.c) */
short world_rt_source_detail_most(long definition, long object_index);
/* a definition's details that draw geometry of their own (each as
world_rt_source_detail could give it: the first detail of the same
geometry), at most maximum; their count */
short world_rt_source_details(long definition, short *details, short maximum);
/* the map's object definitions' tag indices (each tag of the object group
or a group of it), at most maximum (definitions NULL: none written); their
count */
long world_rt_source_definitions(long *definitions, long maximum);
/* a definition's model's render mesh, its model's space (its default pose),
each vertex with its nodes: its regions' permutations (the detail's code's
choice) at a detail (world_rt_source_detail's: the geometry
drawn), the opaque parts first, then
the alpha-tested ones, the transparent ones counted (left_out). Its counts,
then (arrays given) its data; with inverses (room for WORLD_RT_NODES), each
node's default inverse, the model's space into the node's (a row-major
3x4); its triangles (0 none) */
long world_rt_source_model_mesh(long definition, short detail, struct world_rt_source_mesh *mesh,
	float (*inverses)[3][4]);
/* ... and its additive transparent parts alone (a Pelican's bay lights:
transparent shaders drawn adding to the frame), the ray-traced scene's
glows (world_rt.c's GLOW instances), each material's base map the shader's
first map, its flags transparent (and two-sided where it is drawn so); as
world_rt_source_model_mesh, counted where the arrays are not given */
long world_rt_source_model_glows(long definition, short detail, struct world_rt_source_mesh *mesh);
/* a map's texture as the renderer has it now (its header: NULL while it is
not loaded, which this asks for) */
void const *world_rt_source_texture(struct world_rt_source_map const *map);
/* the same, read now where it is not yet loaded and waited for (a map's
load: world_rt.c's preload) */
void const *world_rt_source_texture_now(struct world_rt_source_map const *map);
/* ... a cube map's (a light's gel), the same */
void const *world_rt_source_cube_texture(struct world_rt_source_map const *map);
/* a lightmap page's size from its bitmap tag (width | height << 16; 0 none),
its texels never read: the live bake's store density (#1699) */
unsigned long world_rt_source_lightmap_size(struct world_rt_source_map const *map);
/* whether an object can never move, from its tags and the scenario (#1699,
~/dev/rt2-engine-static-design.md section 1): scenery, sound scenery or a
light fixture, attached to nothing, with no animation graph, in no device
group, its name (if any) not among the scripts' strings. A hint (the
renderer demotes what it sees move); answered once an object handle, until
world_rt_source_still_forget (a map unloaded). Read only */
int world_rt_source_still(long object_index);
void world_rt_source_still_forget(void);
/* world_rt_source_still's and world_rt_source_placed's answers forgotten
where the objects' next handle has gone back since the last call (their
array emptied, a game state read: a handle answered for may name another
object from then). Each frame */
void world_rt_source_still_check(void);
/* whether an object is one the level's lightmaps were made with: scenery,
a machine, a control or a light fixture on no other object, standing at
one of the scenario's placements of its definition (whatever its name or
animations: it may move later, a door that opens). Answered once an object
handle, until world_rt_source_still_forget. Read only */
int world_rt_source_placed(long object_index);
/* the map's objects' choices of permutations kept, each a definition's,
for world_rt_source_detail and world_rt_source_details (an object's other
choice kept as it is first drawn); forgotten as the map unloads */
void world_rt_source_permutations_gather(void);
void world_rt_source_permutations_forget(void);
/* the engine's one material evaluation (~/dev/rt2-material-pass.md): a
shader's (its tag index) evaluation as drawn with the permutation, from its
tag (0: not a class the evaluation has yet, eval's class NONE); and its
animated values at the game's time in seconds (0: none animate) */
int world_rt_source_material_eval(long shader, short permutation, int as_model, struct world_rt_source_eval *eval);
int world_rt_source_material_frame(long shader, double game_time, struct world_rt_material_frame *frame);
/* the frame's game time in seconds, as the rasterizer draws it (its frame
parameters') */
double world_rt_source_game_time(void);
/* a shader's definition's address (its tag index; NULL none); and the
tag index of a shader definition's address (NONE: not a loaded shader's),
and a shader's description as a material (its tag index: as a mesh's
materials are described) */
void const *world_rt_source_shader_address(long shader);
long world_rt_source_shader_index(void const *address);
void world_rt_source_material_of_shader(long shader, struct world_rt_source_material *material);
/* an image's serial (xgpu_images.h's: it changes as its pixels do), 0 once
it is deleted */
unsigned long world_rt_source_image(unsigned int image);
/* the textures the texture cache has let go of so far (a count that only
grows): a map's texture found loaded holds its header until it changes */
unsigned long world_rt_source_texture_evictions(void);
/* a map's 2D texture's texels (ARGB words) at its first level no larger
than largest each way, and that level's size: the caller lets them go by
world_rt_source_texels_free (their heap is the renderer's, not the game's
free); NULL where it cannot be read (lt_lights.c's glowing particles'
sprites) */
unsigned long *world_rt_source_texels(struct world_rt_source_map const *map, unsigned long largest,
	unsigned long *width, unsigned long *height);
void world_rt_source_texels_free(unsigned long *texels);
/* an object's shading as it is drawn this frame (render_interpolation's):
its function values and change colours A to D, the game's time (seconds),
and its regions' permutations and destroyed flags (bit per region) */
struct world_rt_source_shading
{
	float values[4], colours[4][3], time;
	unsigned char permutations[8];
	unsigned int destroyed;
};
/* (FALSE: no such object) */
int world_rt_source_shading(long id, struct world_rt_source_shading *shading);
/* a definition's model's shaders (their tag indices, at most maximum; 0
none); and the colours a model's draw of the shader takes for the object
at the frame's game time, as rasterizer_xbox_models.c's draw sets its
combiners' constants: the self-illumination's (stage 1's c0) and the
change colour (stage 2's c0), D3DCOLOR words quantized as uploaded (FALSE:
not a shader a model's draw evaluates, or no such object) */
long world_rt_source_definition_shaders(long definition, long *shaders, long maximum);
int world_rt_source_model_colours(long id, long shader, double game_time, unsigned int *si, unsigned int *cc);
int world_rt_source_model_colours_with_shading(long id, long shader, double game_time,
	struct world_rt_source_shading const *shading, unsigned int *si, unsigned int *cc);
/* the frame's instances' colours (halo_world_rt_instance_colours; as
xgpu_stream.h's XGPU_WORLD_AO_MESH_INSTANCE_COLOURS): a word pair per
instance, in the instances' order (its entries' first word past the pairs,
their count), then the entries, three words each (a material's index
among the map's, its self-illumination colour and change colour), at most
xgpu_stream.h's XGPU_WORLD_RT_INSTANCE_COLOUR_ENTRIES of them (the hit
table's room: those past it are left out and logged) */
#define WORLD_RT_INSTANCE_COLOUR_ENTRIES (4096 * 4)
void halo_world_rt_instance_colours(unsigned int const *words, unsigned long count);
/* an additive part's glow (its shader's tag index, a transparent generic or
chicago shader drawn adding) as an object of that shading draws it at the
frame's game time (NULL: none's, its functions 0 and change colours white):
the draw's combiners, constants, map flags and transforms and fade into
glow (rasterizer_xbox_transparent_geometry.c's rasterizer_transparent_glow;
its instance, material and slots left as they were), its maps' bitmaps into
maps; FALSE where it is not a glow the light tree runs (a cube or
screen-space first map, one scaled by distance, a numeric display) */
int world_rt_source_glow(long shader, struct world_rt_source_shading const *shading, struct world_rt_glow *glow,
	struct world_rt_source_map maps[4]);
/* the same still, at game time 0 (its maps' animations and functions at
their start), so it is the same every frame and the bake's light of it is
too: shading an object's (its functions and change colours: a field
generator's colour is its change colour), NULL the structure's, drawn with
no animation as the structure's draws are */
int world_rt_source_glow_still(long shader, struct world_rt_source_shading const *shading, struct world_rt_glow *glow,
	struct world_rt_source_map maps[4]);
/* the frame's glows (as xgpu_stream.h's WORLD_AO_MESH _GLOWS), sent before
its instances as they change */
void halo_world_rt_glows(struct world_rt_glow const *glows, unsigned long count);
/* facts for the renderer (#1699; xgpu_stream.h's WORLD_AO_MESH
_INSTANCE_FACTS and _TEXTURE_FACTS, kind WORLD_RT_FACTS_*): pairs of words,
count of pairs */
enum
{
	WORLD_RT_FACTS_INSTANCES = 11,
	WORLD_RT_FACTS_TEXTURES = 12,
	/* (an instance's facts' still bit: xgpu_stream.h's XGPU_WORLD_RT_FACT_STILL) */
	WORLD_RT_FACT_STILL = 1,
	/* (and its placed bit: xgpu_stream.h's XGPU_WORLD_RT_FACT_PLACED) */
	WORLD_RT_FACT_PLACED = 2,
};
void halo_world_rt_facts(unsigned int kind, unsigned int const *pairs, unsigned long count);
/* interactive water ripples and wakes (xgpu_stream.h's
XGPU_WORLD_AO_MESH_WATER_WAKES, struct xgpu_world_rt_water_wake): up to
WORLD_RT_WATER_WAKES active ripple impulses per frame */
#define WORLD_RT_WATER_WAKES 32
struct world_rt_water_wake
{
	float pos[3];
	float age;
	float radius_scale;
	float strength;
	float wave_speed;
	float foam_bias;
};
void halo_world_rt_water_wakes(const void *wakes, unsigned int count);
unsigned int world_rt_source_water_wakes(struct world_rt_water_wake *wakes, unsigned int maximum);
void world_rt_source_water_wakes_reset(void);
void halo_world_rt_water_impact(float x, float y, float z, float strength, float radius);
/* unified RT weather state (xgpu_stream.h's XGPU_WORLD_AO_MESH_WEATHER,
struct xgpu_world_rt_weather): 0=none, 1=rain, 2=snow; flags bit 0 = 1P visor */
#define WORLD_RT_WEATHER_NONE 0u
#define WORLD_RT_WEATHER_RAIN 1u
#define WORLD_RT_WEATHER_SNOW 2u
#define WORLD_RT_WEATHER_FLAG_VISOR 1u
#define WORLD_RT_WEATHER_FLAG_SKY_VALID 2u
#define WORLD_RT_WEATHER_FLAG_SKY_VISIBLE 4u
struct world_rt_weather
{
	unsigned int kind;
	float precip_intensity;
	float surface_intensity;
	float fall_speed;
	float wind[3];
	float flake_size;
	float tint[3];
	float ripple_rate;
	unsigned int flags;
};
void halo_world_rt_weather(struct world_rt_weather const *weather);
int world_rt_source_weather(struct world_rt_weather *weather);
/* procedural 3D volumetric explosions, fireballs, plasma bursts, fuel rods,
wraith mortars, needler supercombines and refractive shockwaves
(xgpu_stream.h's XGPU_WORLD_AO_MESH_BLASTS, struct xgpu_world_rt_blast):
up to WORLD_RT_BLASTS active volumetric blasts per frame */
#define WORLD_RT_BLASTS 16u
enum
{
	WORLD_RT_BLAST_FIRE = 0u,
	WORLD_RT_BLAST_PLASMA = 1u,
	WORLD_RT_BLAST_FUEL_ROD = 2u,
	WORLD_RT_BLAST_WRAITH = 3u,
	WORLD_RT_BLAST_NEEDLER = 4u,
	WORLD_RT_BLAST_VEHICLE = 5u,
	WORLD_RT_BLAST_FRAG = 6u,
};
struct world_rt_blast
{
	float pos[3];
	float age;
	float radius;
	float duration;
	unsigned int kind;
	unsigned int seed;
};
void halo_world_rt_blasts(struct world_rt_blast const *blasts, unsigned int count);
unsigned int world_rt_source_blasts(struct world_rt_blast *blasts, unsigned int maximum);
void world_rt_source_blasts_reset(void);
void halo_world_rt_blast(float x, float y, float z, float cutoff_radius, float damage_upper,
	char const *effect_name, char const *damage_name);
/* unified 3D emissive & volumetric effect primitives (xgpu_stream.h's
XGPU_WORLD_AO_MESH_VOL_EFFECTS, struct xgpu_world_rt_vol_effect): up to
WORLD_RT_VOL_EFFECTS active capsules, beams, smoke tubes, and arcs per frame */
#define WORLD_RT_VOL_EFFECTS 512u
enum
{
	WORLD_RT_VOL_EFFECT_CAPSULE = 0u,
	WORLD_RT_VOL_EFFECT_BEAM = 1u,
	WORLD_RT_VOL_EFFECT_SMOKE_TUBE = 2u,
	WORLD_RT_VOL_EFFECT_ARC = 3u,
};
#define WORLD_RT_VOL_EFFECT_FLAG_FIRST_PERSON (1u << 8)
#define WORLD_RT_VOL_EFFECT_FLAG_TURBULENT    (1u << 9)
#define WORLD_RT_VOL_EFFECT_FLAG_ADDITIVE     (1u << 10)
struct world_rt_vol_effect
{
	float p0[3];
	float r0;
	float p1[3];
	float r1;
	float color0[3];
	float alpha0;
	float color1[3];
	float alpha1;
	unsigned int kind_flags;
	unsigned int seed;
	float phase;
	float param;
};
void halo_world_rt_vol_effects(struct world_rt_vol_effect const *effects, unsigned int count);
unsigned int world_rt_source_vol_effects(struct world_rt_vol_effect *effects, unsigned int maximum);
void world_rt_source_vol_effects_reset(void);
/* world-space path-traced PBR fluid blood decals (xgpu_stream.h's
XGPU_WORLD_AO_MESH_BLOOD_DECALS, struct xgpu_world_rt_blood_decal) */
#define WORLD_RT_BLOOD_DECALS 512u
enum
{
	WORLD_RT_BLOOD_HUMAN = 0u,
	WORLD_RT_BLOOD_ELITE = 1u,
	WORLD_RT_BLOOD_GRUNT = 2u,
	WORLD_RT_BLOOD_HUNTER = 3u,
	WORLD_RT_BLOOD_HUNTER_GLOW = 4u,
	WORLD_RT_BLOOD_FLOOD = 5u,
	WORLD_RT_BLOOD_JACKAL = 6u
};
#define WORLD_RT_BLOOD_FLAG_SMEAR (1u << 8)
#define WORLD_RT_BLOOD_FLAG_BOOTPRINT (1u << 9)
#define WORLD_RT_BLOOD_FLAG_BOOT_RIGHT (1u << 10)
#define WORLD_RT_BLOOD_FLAG_TIRE (1u << 11)
struct world_rt_blood_decal
{
	float pos[3];
	float radius;
	float normal[3];
	float age_sec;
	float tangent[3];
	float aspect;
	unsigned int species_flags;
	unsigned int seed;
	float intensity;
	float slab_depth;
};
void halo_world_rt_blood_decals(struct world_rt_blood_decal const *decals, unsigned int count);
/* Hillaire (EGSR 2020) physical atmosphere & volumetric cloud skybox parameters
(xgpu_stream.h's XGPU_WORLD_AO_MESH_SKY_ATMO, struct xgpu_world_rt_sky_atmo) */
#define WORLD_RT_SKY_ATMO_FLAG_ON 1u
#define WORLD_RT_SKY_ATMO_FLAG_CLOUDS 2u
#define WORLD_RT_SKY_ATMO_FLAG_NIGHT 4u
#define WORLD_RT_SKY_ATMO_FLAG_OVERCAST 8u
#define WORLD_RT_SKY_ATMO_FLAG_HAS_SUN 16u
#define WORLD_RT_SKY_ATMO_ARCHETYPE_SHIFT 8u
#define WORLD_RT_SKY_ATMO_ARCHETYPE_MASK 15u
#define WORLD_RT_SKY_ATMO_ARCH_TEMPERATE 0u
#define WORLD_RT_SKY_ATMO_ARCH_TROPICAL 1u
#define WORLD_RT_SKY_ATMO_ARCH_DESERT 2u
#define WORLD_RT_SKY_ATMO_ARCH_TWILIGHT 3u
#define WORLD_RT_SKY_ATMO_ARCH_ALPINE 4u
#define WORLD_RT_SKY_ATMO_ARCH_SWAMP 5u
struct world_rt_sky_atmo
{
	unsigned int enabled_flags;
	unsigned int sky_gen;
	float time_sec;
	float night_factor;
	float sun_dir[3];
	float sun_angular_radius;
	float sun_color[3];
	float sun_power;
	float ambient_tint[3];
	float ambient_power;
	float horizon_fog_color[3];
	float fog_density;
	float rayleigh_scale;
	float mie_scale;
	float ozone_scale;
	float mie_g;
	float cloud_coverage;
	float cloud_density;
	float cloud_altitude;
	float cloud_thickness;
	float cloud_tint[3];
	float wind_speed;
};
void halo_world_rt_sky_atmo(struct world_rt_sky_atmo const *atmo);
/* a definition's nodes (at most WORLD_RT_NODES), its bounding sphere in
its model's space (centre, radius) and whether it is an item (a weapon,
equipment or garbage); 0 if it has none */
short world_rt_source_definition(long definition, float sphere[4], int *item);
/* a node's collision geometry's triangles in its own space (as above), of
one of its permutations (the BSP of that index: collision_models.c): how
many (0 none); and how many permutations it has */
long world_rt_source_node(long definition, short node_index, short permutation, float *triangles, long maximum);
short world_rt_source_node_permutations(long definition, short node_index);
/* the first local player's first-person weapon (which 0) or hands (1) as
drawn since world_rt_source_first_person_next was last called: its model's
tag index (as a definition: world_rt_source_definition and _model_mesh take
it), the unit holding it, its nodes (world space, at most maximum); 0 none
drawn */
short world_rt_source_first_person(int which, long *model, long *unit, struct world_proxies_frame *frames, short maximum);
void world_rt_source_first_person_next(void);
/* the first-person models as drawn forgotten: their tag indices are the
unloading map's (world_rt_map_unloaded; the next map's first frame would
read them before its own first-person view is drawn) */
void world_rt_source_first_person_forget(void);
/* a definition's tag's name (HALO_WORLD_AO_COUNTS' log) */
char const *world_rt_source_name(long definition);
/* a shader's type (shaders.c's _shader_type_*; -1 not a shader's tag) */
int world_rt_source_shader_type(long shader);

#endif
