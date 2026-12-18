/*
XGPU_VULKAN_LT2_BAKE.C

lt2, lane C (xgpu_vulkan_lt2.h, docs/lt2.md): the bake of the still world's
light on the structure's triangles, its disk cache, and the still image.

THE STILL WORLD: the structure (the BSP, and the scenery placed as its
instances: world_rt.c's lightmapped placements, which a level's scenery
mostly is with the pass on) and the objects classed still
(XGPU_VULKAN_INSTANCE_STILL: scenery that can never move, by the game's
world_rt_source_still, not yet seen to move), and the objects the level's
lightmaps were made with that may move (the scenery and devices standing
at their scenario placements, the game's world_rt_source_placed: a door,
a tree that sways), counted in the set where they first stood
(xgpu_vulkan_rt.c's rt_held), so that the
bake sees the world the lightmaps saw and its ratio to its own low-pass
(lt2_still.comp's anchor) holds no light the lightmap lacks. Their set
(the placements and those objects, xgpu_vulkan_rt_store_still) is kept
with the bake (file_set: what the bake shown holds). A
bake begins once its inputs are whole (lt2_bake_inputs_whole: the level's
first tick run, no still light waiting for its gel), with the set as it
is; once the set has stayed the same a second (the scene's lists filling
in as the map loads), what differs from the one it holds is baked again in its boxes, and one
that comes or goes later (a demoted object's place too) is baked again
where it stands, as bake_changed's boxes (lt2_bake_against). A placed
object the bake holds (its signature's lowest bit, xgpu_vulkan_rt.c's) is
kept in it while it is not there, as rt_held keeps one that moved: a
level's script may make its placed objects some ticks after the loading
screen lets go (a10's 98 instances of doors, devices and emitters at tick
3, after its BSP switch at tick 2), or take them away; the bake read from
its file at the next load, made with them, is the bake to show, not one
to make again as they come. (Each load of a10 baked twice: once without
them behind the loading screen, 16 s, once with them as it played, each
file the other's to undo.) A file of an older set (no such bit) differs
once, and is made again.

THE BAKE. The light store's lattice (xgpu_vulkan_rt.c's rt_store_*: each
triangle of the level's structure a lattice of texels as fine as its
lightmap texel, xgpu_vulkan_rt_store_lattice), its texels in lt2's own
buffer (lt/lt2_still.glsl's layout). It holds, at each texel, the still
lamps' direct light with their shadows from the still world (the level's
emissive triangles: xgpu_vulkan_lt_emitters' and the structure's
self-illuminated shaders' with radiosity power; lane D's still lights),
and every bounce of all the light the still world sends: the sky's light,
the suns' bounce and the lamps' (lt/lt2_bake.glsl says what one sample
takes). The suns' own direct light is lane F's, traced per pixel; the bake
keeps each sun's visibility from the still world (lane D's first four
suns, drawn over the disk as lane F draws them), for its bounce and for
its readers' hits (lt/lt2_still.glsl's lt2_still_sun_at, _whole_at): a
bake lookup is the whole still answer at a hit, with no ray.

It converges before its readers take it (xgpu_vulkan_lt2_bake_ready), in
slices: a
number of texel samples a frame, made from the GPU time the frame may give
it (LT2_BAKE_BUDGET_MS at least, more where the frame's GPU time leaves
room under LT2_BAKE_FRAME_MS) at the rate its own timestamps measure, so a
weaker GPU bakes over more frames, never dropping frames for it. It
reads no sky map: its sky is the sky tag's (lt/lt2_sky_tag.glsl), so a
bake never waits for the drawn sky (#1716's wait, and an interior's bake
made without it, went with the drawn sky's light). Its
passes give every texel one sample each,
LT2_BAKE_SAMPLES of them, in five rounds, each twice the last (an
eightieth of them, then two, four and eight), then the rest: the first
bounce is there after a few passes. Each round ends with each texel's whole
light frozen (layer 5, lt/lt2_bake_freeze.comp) and its gather's sums
started again from their mean as one sample;
the bake's own rays read only that frozen light at their hits, so each
round's gather is one bounce over the last's whole light (the first's
none: four bounces in all, past which an interior's albedos leave little)
and no sample reads a mean still filling: the bake is the same however its
passes are sliced over the frames, whatever the GPU's speed. Last, the
gather is smoothed over each texel's lattice neighbours
(lt/lt2_bake_smooth.comp), and every layer stitched across the triangles'
edges (lt/lt2_bake_stitch.comp: each triangle's lattice is sampled on its
own, so two sharing an edge each held their own estimate of the light
along it, and the bake stepped there; an edge's texels now take the mean
of both sides', a corner's its fan's, where the surface goes on smoothly:
xgpu_vulkan_rt.c's edges' table). Each sample's two
gather directions are the texel's own low-discrepancy sequence
(lt/lt2_bake.glsl's R4), the lamps drawn by RIS: the noise left is well
under a display step on the gather's smooth light.

A bake done is copied to the bake shown (texels_shown, lamps_shown),
which every reader reads from then on, while a bake begun again (other
lights, the still set changed, a list's boxes) goes on in the buffers
apart, from nothing, and is shown once, when it is done: never its means
under way, which change each pass (b40's BSP 8, its walls and floor
stepping as a bake begun again ran). Only a lattice's first bake, with none
shown, is shown under way (lt/lt2_still.glsl's lt2_still_shown, the row's
w): its means so far, the lamps' light at once and the bounces as the
rounds add them, its first pass made in its first frame, every texel
sampled before the still image reads them: a level whose bake has no file
(a BSP first entered) is never dark a frame while it bakes. A replay
(HALO_LT2_BAKE_BY_WORK) slices by work, not by the GPU's time.

THE CACHE. A whole bake is written to the caches' folder (host_vulkan.c's:
XDG_CACHE_HOME/openh1 or ~/.cache/openh1, LOCALAPPDATA\OpenH1 on Windows;
HALO_LT2_BAKE_CACHE another, "" none) as lt2_bake/<key>.bin, the key a
hash of the bake's version, settings and kernels' code (lt2_bake_code), of
what the structure is (its
geometry, its triangles' materials' records and evaluations, the lattice)
and of its lights (the lamps' records and the suns'): each BSP of a level
its own file, kept across its switches, and a later load of the same
structure with the same lights reads it in place of baking. Beside its
texels (14 half floats and the suns' four visibilities' bytes each,
lt/lt2_bake_pack.comp) the file keeps the still set it was baked with:
read back, what differs from the set then (a crate demoted, a body gone)
is baked again in its boxes, not the whole. It is tried as each whole
bake begins, its texels read on a thread of their own while that bake is
shown, then unpacked over it on the GPU (lt/lt2_bake_unpack.comp); a whole bake is read back without
waiting for the GPU and written on a thread of its own: neither holds the
frame.

THE STILL IMAGE (lt/lt2_still.comp) and the still direction: the bake read
at each pixel of the structure that the vis names, no rays.

THE LOADING SCREEN'S HOLD (xgpu_vulkan_lt2_bake_hold): a level is never
played on a bake under way. As a map loads, the game asks after its first
picture whether its bake is settled (made whole, or read from its file, and
the still lights and set steady since: nothing to bake again); while it is
not, the game keeps the loading screen up and draws its frames unseen (the
host presents none while the loading screen holds), with no tick of its
simulation in a game of this machine alone (port/linux/game/lt2_bake_hold.c),
and the bake takes LT2_BAKE_HOLD_MS of GPU time a frame (HALO_LT2_BAKE_HOLD_MS)
in place of a played frame's least (up to LT2_BAKE_HOLD_SLICE_MOST samples),
lt2 drawing nothing else meanwhile (xgpu_vulkan_lt2_bake_holding: lane D's
lights and the bake alone; no other lane, no air, no still image, no light:
the Deck's lanes are some 20 ms of each unseen frame), until the bake is
whole. Its progress is logged every two seconds. A hold lets go (settled,
or by its escapes below) only once lt2 has drawn LT2_BAKE_HOLD_WHOLE_FRAMES
frames whole since the last it left its lanes out of, lane H's reflection
scales made for the bake (lt2_bake_hold_light): the game shows the frame
it drew before it asked, and a frame of the hold has no light, its
structure left out (#1767's first frames after a fresh bake: the sky over
an empty world). The hold's answer carries the bake's
progress and its seconds left at its pace so far, which the loading screen
shows ("BAKING LIGHT n%"). It never hangs: a hold past LT2_BAKE_HOLD_SECONDS
(HALO_LT2_BAKE_HOLD, 0 never holds), or one whose bake has made no progress
for LT2_BAKE_HOLD_IDLE_SECONDS, is let go, said in the log, and that
lattice's bake goes on as frames are played, as before the hold.

xgpu_vulkan_lt2_bake_changed: the texels on the triangles in the boxes
taken again from nothing (a list, its own passes), the rest kept and read
meanwhile; a full bake when there are too many.
*/

#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt_lights.h"
#include "xgpu_vulkan_lt2_materials.h"
#include "pt/pt_cluster_pvs.h"
#include "host.h"
#include "../game/lt_sky_fill.h"

#include <errno.h>
#include <math.h>
#include <pthread.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

/* (xgpu_vulkan_rt.c's rt_store_* section: lane C's) */
uint32_t xgpu_vulkan_rt_store_lattice(uint32_t most, uint64_t *made);
uint32_t xgpu_vulkan_rt_store_metadata_only(uint64_t *made);
int xgpu_vulkan_rt_store_dump(const char *path, const uint32_t *lamps, uint32_t lamp_count_words);
int xgpu_vulkan_rt_store_info(uint32_t *mesh, uint32_t *triangles, uint64_t hash[2]);
int xgpu_vulkan_rt_store_emitters(float (*out)[16], int most);
uint32_t xgpu_vulkan_rt_animated_emitter_kind(uint32_t t, const float e1[3], const float e2[3]);
uint32_t xgpu_vulkan_rt_match_animated_emitter(const float corners_in[9], float out_c0[3], float out_e1[3],
	float out_e2[3]);
int xgpu_vulkan_rt_store_glows(float (*out)[16], int most);
int xgpu_vulkan_rt_store_still_glows(float (*out)[16], uint32_t (*jobs)[4], int most);
int xgpu_vulkan_rt_store_glow_maps_found(uint32_t at, uint32_t count);
int xgpu_vulkan_rt_store_material_maps_found(uint32_t material);
int xgpu_vulkan_rt_store_object_glows(float (*out)[16], int most, uint64_t hash[2]);
void xgpu_vulkan_rt_store_object_glows_baked(const uint32_t *objects, int count);
void xgpu_vulkan_rt_store_material_glow_hash(uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t));
void xgpu_vulkan_rt_store_glow_draw_hash(uint32_t mesh_id, uint32_t triangle, uint32_t glows_at, uint32_t glow_count,
	uint32_t material, uint64_t hash[2], uint64_t (*slot_hash)(uint32_t));
int xgpu_vulkan_rt_store_object_glow_key(uint32_t mesh_id, uint32_t material, uint32_t built_id, uint32_t glows_at,
	uint32_t glow_count, const uint64_t shader_hash[2], uint64_t (*slot_hash)(uint32_t), uint64_t app_key[2]);
uint32_t xgpu_vulkan_rt_store_texels_in(const float (*boxes)[2][3], int count, uint32_t *list, uint32_t most);
int xgpu_vulkan_rt_store_still(uint64_t hash[2], float (*boxes)[2][3], int most, int reset);
int xgpu_vulkan_rt_store_still_entries(uint64_t *signatures, float (*boxes)[2][3], int most);
float xgpu_vulkan_rt_timestamp_period(void);
void xgpu_vulkan_rt_store_lightmaps(uint32_t *pages, uint32_t *loaded);
/* the anchor's image (lane C's own slot 1, lt/lt2_still.glsl's LT2_IMAGE_STILL_ANCHOR): rgb the lightmap over the
bake's light low-passed to the lightmap's texel at a structure pixel, by which lane F's suns are anchored; a 1 where
anchored, 0 not */
#define LT2_IMAGE_STILL_ANCHOR (LT2_IMAGE_OWN_STILL + 1)

/* the bake's version (a change of what a texel holds or how it is made:
the disk cache's files of another are not read). 6: the ray scene's objects
traced as their own permutations (world_rt_game.c), so a bake made with a
placed rock's other variant in its place is made again, not read; the still
set's signatures alone (a mesh's counts) need not tell two variants apart.
7: a gather ray's hit on a surface of no texels (a still object's) takes
the sky and the bounce by one cosine ray more, not its direct light alone
(lt/lt2_bake.comp's lt2_bake_hit_light). 8: the bake stitched across its
triangles' edges (lt/lt2_bake_stitch.comp). 9: a texel's suns judged by lane
F's rule (lt/lt2_bake.glsl's lt2_bake_suns_seen: the interpolated normal's
horizon, the smoothed origin only outward), so the anchor's ratio holds two
answers to one question. 10: only a ray that leaves below its triangle's
plane starts on the smoothed origin, lane F's rule (lt/lt2_direct.glsl's
lt2_receiver_lift); the others from the flat point. 11: the sky's light the
sky tag's, as the lightmap tool lit the level (its dome and its wide fills,
lt2_bake_list_suns), not the drawn sky map's. 12: the suns' rays end at the
lightmap tool's reach (lt/lt2_common.glsl's LT2_SUN_TOOL_REACH). 13: half
the lamps' candidates from each triangle's near lamps (lt/lt2_bake_near.comp):
the same light, far less noise where a lamp is near. 14: alpha-blended
sheets (b30's waves, a30's waterfalls) left out of the scene, so they cast
no shadow (world_rt_game.c's material_transmission). 15: an alpha-tested
surface's map tested at its finest level where a ray meets it, not at the
texel's footprint (lt/lt2_bake.glsl's lt2_bake_candidate): the Covenant's
grates let their circuits' light through. 16: the still lights every one of
the BSP's from its load, whatever is in view (lt_lights.c's still survey), so
a key is the BSP's lights, not a view's. 17: every self-illuminated
triangle's glow (LT2_BAKE_GLOWS_MOST), not the first 8192. 18: each texel's
suns seen (lt/lt2_still.glsl's word 24, in the file the moment's word's high
half), which lane F's suns' rays leave out where none was. 19: the still
objects' glows the bake's lamps (lt2_bake_object_glows), and a gather ray's
hit on an object no light of its emission (it is a lamp, or lane D's) */
#define LT2_BAKE_VERSION 19u
/* (lt/lt2_still.glsl's, lt/lt2_bake.glsl's: 25 words) */
#define LT2_BAKE_TEXEL_BYTES 100u
/* the words of lt/lt2_bake_alpha.comp's scratch past a lattice of texels
texels (lt/lt2_still.glsl's lt2_alpha_scratch: its histogram, then alpha,
alpha_lo, the count, the texels' reach, then the local alpha's hash
table, three words a slot, its slots twice the texels, a power
of two, at least 2^16), and the texels' room it takes in the buffer */
static uint32_t lt2_bake_alpha_words(uint32_t texels)
{
	uint32_t slots = 1u << 16;

	while (slots < 2u * texels && slots < (1u << 30))
		slots <<= 1;
	return 256u + 10u + 3u * slots;
}

static uint32_t lt2_bake_alpha_texels(uint32_t texels)
{
	return (lt2_bake_alpha_words(texels) + LT2_BAKE_TEXEL_BYTES / 4u - 1u) / (LT2_BAKE_TEXEL_BYTES / 4u);
}
/* the texels a frame of lt/lt2_bake_power.comp's pass over the texels takes */
#define LT2_BAKE_POWER_SLICE (1u << 17)
/* (a glow's lamp, a self-lit structure surface lit at what it draws,
scene-referred (lt2_bake_glows), more than any light the lightmap tool gave
it, is apart from the anchor (lt/lt2_still.glsl's "the lamps apart"): its
word 11 a float, 1 plus the share of its light the lightmap holds, its
lamp's that it took the place of; 0 not a glow) */
/* a structure glow's light over what it draws, on top of its material's
glow_light and emission_scale (port/assets/rt/materials.toml): 1, as an
object's glow (#1913's rule): a self-lit surface gives off what it draws,
and only one authored as a lamp there (glow_light, with its reason) more.
(Until 2026-12-06 every structure glow was lit x75, chosen by eye on b40
with the drawn radiance then measured at a blurred mip, several times too
dim: honestly measured, x75 washed Blood Gulch's floor red from its signs.)
HALO_LT2_GLOW_EMISSION another, for a look */
#define LT2_BAKE_GLOW_EMISSION 1.0f
/* (a structure glow's file lamp: its lifted triangle's middle within this
of the glow's, world units: lt_emitters.c lifts its triangles 0.01) */
#define LT2_BAKE_GLOW_MATCH 0.05f
/* a glow's fixture (lt2_bake_glow_fixture): the share of its light thrown
back onto what it is mounted on, and from how far off it, world units */
#define LT2_BAKE_GLOW_BACK 0.5f
#define LT2_BAKE_GLOW_LIFT 0.15f
#define LT2_BAKE_SUNS 8
/* (the sky's lights after the suns: 8 words each, lt/lt2_sky_tag.glsl's) */
#define LT2_BAKE_SKY_AT (4u + LT2_BAKE_SUNS * 16u)
#define LT2_BAKE_SKY_MOST 8u
#define LT2_BAKE_LAMPS_AT (LT2_BAKE_SKY_AT + LT2_BAKE_SKY_MOST * 8u)
#define LT2_BAKE_LAMP_TRIANGLE 0u
#define LT2_BAKE_LAMP_FIXTURE 1u
/* (a lamp's kind its word 3's low bits; a fixture's lift above them, in
1e-4 wu: lt/lt2_bake.glsl's) */
#define LT2_BAKE_LAMP_KIND_BITS 8u
#define LT2_BAKE_LAMP_LIFT_UNIT 1.0e-4f
#define LT2_BAKE_LAMP_STILL 3u
#define LT2_BAKE_LAMP_BASE_MASK 3u
#define LT2_BAKE_LAMP_QUAD 4u
#define LT2_BAKE_LAMP_ANIMATED 8u
#define LT2_BAKE_LAMP_SWAPPED 16u
#define LT2_BAKE_QUAD_MAX_EDGE 12.0f
#define LT2_BAKE_ROW_GROUPS 16384u
#define LT2_BAKE_FROM_LIST 1u
#define LT2_BAKE_KEEP 2u
#define LT2_BAKE_GATHER 4u
#define LT2_BAKE_SEED 8u
/* lt/lt2_bake_stitch.comp's: the layers it stitches (the lamps, their
direction, the suns', the gather, its moment), and its step that joins a
layer from its copy (own.work's w) */
#define LT2_BAKE_STITCH_LAYERS 5
#define LT2_BAKE_STITCH_JOIN 16u
/* the structure's self-illuminated lamp triangles' room at first (it
doubles to their count) */
#define LT2_BAKE_SELF_LIT_FIRST 8192
/* the structure's self-illuminated triangles measured for the glows
(lt2_bake_glows: the lamps among them and the glows), and the glows lit.
The Covenant BSPs have up to 12,766 (d20's BSP 3; a50's 10,548): 8192
dropped the last of them in the triangles' order, a third of d20's glow
light and lamps from the ratio. Room for 2.5 times that; with the rest
the lamps stay under lt/lt2_bake.glsl's 16 bits (LT2_BAKE_NEAR_NONE), and
a BSP past it is logged (lt2_bake_glows) */
#define LT2_BAKE_GLOWS_MOST 32768
/* (the lamps' room: what a near list's 16-bit index can name, 0xFFFF
none; the still objects' glowing triangles (lt2_bake_object_glows) as many
as there are, a two-sided one two lamps, within it: c10's BSP 1 has 16563) */
#define LT2_BAKE_LAMPS_MOST 0xFFFEu
#define LT2_BAKE_LAMP_WORDS (LT2_BAKE_LAMPS_AT + LT2_BAKE_LAMPS_MOST * 18u)
/* (a lamp's index in a triangle's near list is 16 bits, 0xFFFF none: every
kind of lamp counts toward it, lt2_bake_triangle and lt2_bake_still_lights
stopping at it) */
_Static_assert(LT2_BAKE_LAMPS_MOST < 0xFFFF, "lt2's lamps past the near list's 16 bits");
/* each structure triangle's near lamps' words, after the lamps' (lt/lt2_bake.glsl's LT2_BAKE_NEAR: past the alias
table, so at most past LT2_BAKE_LAMP_WORDS) */
#define LT2_BAKE_NEAR 32u
/* the settings' defaults: the texels the lattice may take (the old store's
2M: its density by the lightmap's texel, #1706), the samples a texel, the
first slice and its bounds (texel samples a frame), the frame time the
slice is kept under while it bakes, and how long the bake waits for the
level's emitters' set before it bakes without it (a level with none) */
#define LT2_BAKE_TEXELS (1u << 21)
#define LT2_BAKE_SAMPLES 640u
#define LT2_BAKE_SLICE (1u << 18)
#define LT2_BAKE_SLICE_LEAST (1u << 14)
#define LT2_BAKE_SLICE_MOST (1u << 23)
#define LT2_BAKE_FRAME_MS 16.7f
/* the GPU time a frame the bake takes at least (HALO_LT2_BAKE_MS), and at
most where the frame leaves room under LT2_BAKE_FRAME_MS (HALO_LT2_BAKE_
FRAME_MS): a GPU with room bakes in fewer frames, one without in more,
never dropping frames for it. Measured by the bake's own timestamps (its
slices' time over their samples), the slice made from it */
#define LT2_BAKE_BUDGET_MS 1.25f
#define LT2_BAKE_BUDGET_MOST_MS 8.0f
/* (the timing's slots: a timestamp pair a frame, read a few frames later) */
#define LT2_BAKE_TIMED 4
/* (and for its lamps to have stayed the same this long: lane D's still
lights are found over a map's first frames) */
#define LT2_BAKE_STEADY_SECONDS 1.0f
/* the most dispatches of the bake's a frame (a list's few texels take
many passes a frame; each dispatch a descriptor set of lt2's pool, 64 a
frame for every lane) */
#define LT2_BAKE_DISPATCHES 24
/* the boxes bake_changed keeps while a bake is under way */
#define LT2_BAKE_BOXES 256
/* the still set kept with a bake (xgpu_vulkan_rt.c's RT_STILL_MOST) */
#define LT2_BAKE_STILL_MOST 4096
/* the seconds a bake read from its file waits for the still set to stay
the same before what differs from its own is baked again, at most */
#define LT2_BAKE_DIFFER_SECONDS 4.0f
/* the seconds a new lattice's bake waits for its inputs to be whole
(lt2_bake_inputs_whole) at most, before it begins without them (said in the
log): an input that never comes (a gel whose texture never reaches the
scene) leaves the level a bake all the same */
#define LT2_BAKE_INPUTS_SECONDS 4.0f
/* bounded fallback wait for pure PT sources_only mode when not replaying */
#define LT2_BAKE_SOURCES_WAIT_SECONDS 0.25f
/* the loading screen's hold (xgpu_vulkan_lt2_bake_hold): the bake's GPU
time a frame meanwhile, the longest hold, and the longest it may make no
progress */
#define LT2_BAKE_HOLD_MS 40.0f
#define LT2_BAKE_HOLD_SECONDS 300.0f
#define LT2_BAKE_HOLD_IDLE_SECONDS 20.0f
/* (the most texel samples a frame meanwhile) */
#define LT2_BAKE_HOLD_SLICE_MOST (1u << 25)
/* lt2's frames drawn whole (every lane, the light) a hold waits for before
it lets go, once its lanes were left out (lt2_bake_hold_light: the light's
readers a frame behind the bake, lane D's lights' visibility, the air's
history); and the longest it waits for them (lt2 drawing none: let go, the
compose's failure then said) */
#define LT2_BAKE_HOLD_WHOLE_FRAMES 4u
#define LT2_BAKE_HOLD_LIGHT_SECONDS 5.0
/* the frames a hold waits for the level's structure in the scene (a
lattice) before it lets go with none (a level of none, the menus' ring's;
lt2's kernels still being made: its bake then begins as the level plays) */
#define LT2_BAKE_HOLD_SCENE_FRAMES 30
/* source-lit wavefront PT has no static bake: wait only long enough for a real
BSP's structure to appear on frames 1-4 without stalling ui.map / menu maps for
30 frames */
#define LT2_BAKE_HOLD_SCENE_FRAMES_PT 4
/* the cache's file: its magic and the pack image's width */
#define LT2_BAKE_MAGIC "LT2BAKE3"
#define LT2_BAKE_PACK_WIDTH 2048u

enum
{
	LT2_BAKE_NONE,     /* no lattice */
	LT2_BAKE_WAITING,  /* a new lattice: its bake begun this frame */
	LT2_BAKE_STARTING, /* to bake: its texels to empty (all, or the list's) at the frame's draw */
	LT2_BAKE_BAKING,   /* its passes under way */
	LT2_BAKE_WHOLE     /* done (or read from the cache) */
};

/* the file: this, the still set's entries (still of them), the packed
texels (texels of them, 32 bytes each) */
struct lt2_bake_file_header
{
	char magic[8];
	uint32_t version, texels, triangles, samples;
	uint64_t key[2];
	uint32_t still, unused;
};

struct lt2_bake_file_still
{
	uint64_t signature;
	float box[2][3];
};

#define LT2_GLOWS_ENDIAN 0x01020304u
#define LT2_GLOWS_S_MAGIC "LT2GLWS2"
#define LT2_GLOWS_S_VERSION 2u
#define LT2_GLOWS_O_MAGIC "LT2GLWO1"
#define LT2_GLOWS_O_VERSION 1u
#define LT2_GLOWS_O_ENTRIES_MOST 4096u
#define LT2_GLOWS_O_TRIS_MOST 131072u

struct lt2_glows_s_header
{
	char magic[8];
	uint32_t version, endian;
	uint32_t glow_count, glow_senv, glow_still, flags;
	uint64_t key[2];
	uint64_t payload_hash[2];
	float glow_ratio;
	uint32_t reserved;
};
_Static_assert(sizeof(struct lt2_glows_s_header) == 72, "lt2_glows_s_header size");

struct lt2_glows_o_header
{
	char magic[8];
	uint32_t version, endian;
	uint32_t entry_count, total_tris;
	uint64_t bsp_key[2];
	uint64_t payload_hash[2];
};
_Static_assert(sizeof(struct lt2_glows_o_header) == 56, "lt2_glows_o_header size");

struct lt2_glows_o_entry_disk
{
	uint64_t app_key[2];
	uint32_t tri_count, kind;
};
_Static_assert(sizeof(struct lt2_glows_o_entry_disk) == 24, "lt2_glows_o_entry_disk size");

static struct
{
	int read;
	uint32_t texels_most, samples, slice_least, slice_most;
	/* (the texels' buffer's room: the lattice's texels it was made for) */
	uint32_t room;
	float frame_ms, budget_ms;
	/* the bake's own GPU time (its slices' first and last timestamps, a
	pair a slot, read once the GPU is past them): the slots' submission
	and samples, the measured milliseconds a million samples (0: none yet),
	the frames' GPU time as the backend counts it, the last frame's */
	VkDevice device;
	VkQueryPool queries;
	PFN_vkCmdWriteTimestamp write_timestamp;
	PFN_vkCmdResetQueryPool reset_queries;
	PFN_vkGetQueryPoolResults query_results;
	int timing_tried;
	uint64_t timed_serial[LT2_BAKE_TIMED];
	uint32_t timed_samples[LT2_BAKE_TIMED];
	int timed_slot;
	double ms_per_million;
	uint64_t gpu_nanoseconds;
	double frame_gpu_ms;
	/* the buffers (the texels and the list the lattice's size, the lamps at their most) */
	struct xgpu_vulkan_buffer *texels, *lamps, *list;
	/* the bake shown: the texels' and the lamps' buffers as they were when
	the last bake was done (whole, its file's light frozen, its glows' share
	and suns apart made), a copy the readers read while the bake goes on in
	texels and lamps, so that a bake under way never shows (its means change
	each pass, the walls and floor stepping: b40's BSP 8 begun again as its
	floor strips' glows changed); copied once, as a bake is done. Held, its
	bake's serial, the copies' sizes, and whether its suns and lamps apart
	were made */
	struct xgpu_vulkan_buffer *texels_shown, *lamps_shown;
	uint32_t texels_bytes, lamps_bytes;
	int shown_held, shown_alpha, shown_power;
	uint32_t shown_serial;
	/* the slice by work, not by the GPU's time (HALO_LT2_BAKE_BY_WORK, set by
	a replay; or lt2's clock stepped): the same frames bake the same */
	int by_work;
	struct xgpu_vulkan_image *still, *direction, *anchor;
	/* the still light anchored to the BSP's lightmap (HALO_LT2_ANCHOR, 1
	unless "0"); the lightmap pages named and loaded as last logged */
	int anchor_on;
	/* the suns apart never past the lightmap (lt/lt2_still.glsl's "the sun apart"; HALO_LT2_SUN_CAP=0: uncapped,
	checking) */
	int sun_cap;
	/* coplanar triangle light-strip merging into analytical quad lamps (HALO_LT2_QUAD_MERGE, on unless 0) */
	int quad_merge;
	/* (the bake begun without its inputs whole, said for this lattice) */
	int inputs_said;
	uint32_t anchor_pages, anchor_loaded;
	/* the lattice: its making's number, texels, mesh, triangles, the hash
	of what it is of */
	uint64_t made;
	uint32_t count, mesh, triangles;
	uint64_t geometry[2], still_set[2];
	/* the lamps: their words (xgpu_vulkan_lt2_bake.c's lamp_words), their
	count, hash, and what they were made from (the emitters' set's number,
	lane D's still lights' hash, the suns' hash) */
	uint32_t lamp_used, lamp_count;
	/* Conty-Kulla (2018) SAOH hierarchical Light BVH for O(log N) seam-free static lamp importance sampling */
	struct xgpu_vulkan_buffer *lamp_bvh;
	uint32_t *lamp_bvh_words;
	uint32_t lamp_bvh_used, lamp_bvh_room, lamp_bvh_nodes, lamp_bvh_bytes;
	uint32_t lamp_bvh_pvs_gen;
	int lamp_bvh_uploaded, lamp_bvh_pvs_matched;
	float lamp_bvh_probes[8][6];
	uint32_t lamp_bvh_probe_count;
	/* static volumetric spotlight cones clustered from emissive lamp lenses and still spot fixtures */
	struct xgpu_vulkan_lt2_volume_spot volume_spots[256];
	int volume_spot_count;
	/* the lamps' buffer's room for the triangles' near lamps (triangles),
	and the near lamps wanted and made (each lamps' upload or lattice one
	more wanted: lt2_bake_near makes them before the bake's next pass) */
	uint32_t near_room;
	uint64_t near_wanted, near_made;
	uint64_t grid_key[2], grid_generation;
	/* the bake audit (HALO_LT2_AUDIT, a folder; none unset): the halves'
	first word in the texels' buffer (past the alpha's scratch), a whole
	bake's summary to write, the dumps written, and when the lattice was
	made and its whole bake begun (seconds) */
	char audit_dir[512];
	uint32_t audit_at;
	int audit_pending, audit_count;
	double audit_lattice, audit_begun;
	/* (the lamps' parts as last made, for the log's "begun again": the
	emitters' triangles and their set's number, the structure's self-lit
	triangles, lane D's still lights, the list's suns and sky lights; and a
	hash of each part's words) */
	uint32_t parts[5], parts_before[5];
	uint64_t parts_hash[4], parts_hash_before[4];
	uint64_t lights[2];
	int lamps_uploaded, lamp_written;
	uint64_t inputs;
	float waited, steady;
	uint32_t waited_frames;
	/* the key (0: none) */
	uint64_t key[2];
	/* its file being read beside the bake (1 its thread reading, 2 its
	upload to unpack at the draw), the upload; the still set to compare
	with the scene's once that is steady (file_set: the one the bake shown
	was made with), what differs baked again */
	int loading;
	struct xgpu_vulkan_image *load_image;
	int differ;
	/* the texels hold a bake to show (a pass made, or a file read): a
	whole bake begun again starts from their means (LT2_BAKE_SEED), never
	from nothing; the next start's to be seeded */
	int shown, seed;
	/* the bake */
	int state, ready, list_mode, save_pending, present, sources_only, have_lattice;
	const char *sources_how;
	int sources_settled_logged;
	/* (xgpu_vulkan_lt2_bake_serial: one more each bake made whole) */
	uint32_t serial;
	/* the readiness and serial the frame's kernels see (the uniforms' row,
	made in _begin), which the getters say: a bake made whole in a frame's
	draw is the next frame's, for the C and the GPU alike */
	int ready_shown;
	uint32_t serial_shown;
	/* the bake (its serial) whose suns are apart: lt/lt2_bake_alpha.comp's alpha made for it (lt2_bake_alpha) */
	uint32_t alpha_serial;
	int alpha_made;
	/* the bake (its serial) whose texels' shares of the lamps apart
	lt/lt2_bake_power.comp made (lt2_bake_power), its next texel while it
	makes them */
	uint32_t power_serial, power_next;
	int power_made;
	/* the Remaster's terms (HALO_LT2_REMASTER, on unless 0: the glows'
	light, #1804); the glows (lt2_bake_glows): the lattice they were listed
	for, the list, its measure's buffer and submission, each one's drawn
	emission (rgb) and area as measured, whether measured, the lamp ratio */
	int remaster;
	/* a glow's light over what it draws (HALO_LT2_GLOW_EMISSION, else
	LT2_BAKE_GLOW_EMISSION); its fixture's light: the share of it thrown back
	onto its mount (HALO_LT2_GLOW_BACK) from this far off it, world units
	(HALO_LT2_GLOW_LIFT): lt2_bake_glow_fixture */
	float glow_emission, glow_back, glow_lift;
	uint64_t glows_made, glow_list_made;
	int glow_count, glows_measured;
	/* (of them, the self-illuminated triangles first, then the structure's
	additive ones: xgpu_vulkan_rt_store_still_glows, measured by
	lt/lt2_bake_glow_draw.comp into a buffer of their own) */
	int glow_senv, glow_still;
	struct xgpu_vulkan_buffer *glow_still_buffer;
	struct xgpu_vulkan_buffer *glow_buffer;
	uint64_t glow_serial;
	float glow_ratio;
	uint64_t glow_cache_key[2];
	uint32_t glow_cache_flags;
	/* the still objects' glows (lt2_bake_object_glows): the lattice they
	were listed for, the list's hash and count, its measures' buffers
	(the model materials', the additive parts') and submission, whether
	measured; the objects lit and their boxes (the light's reach), the
	last measure's, for what came and went */
	uint64_t object_glows_made, object_glows_hash[2];
	int object_glow_count, object_glows_measured, object_glow_readback;
	struct xgpu_vulkan_buffer *object_glow_buffers[2];
	uint64_t object_glow_serial;
	int object_glow_objects;
	uint32_t pass, next, list_count, frozen;
	int end_step, refreeze;
	float slice;
	/* bake_changed's boxes kept while a bake is under way (all: too many) */
	float boxes[LT2_BAKE_BOXES][2][3];
	int boxes_count, boxes_all;
	int said_baking;
	/* the bake's kernels' stamp it was begun with (xgpu_vulkan_lt2_kernels_stamp) */
	unsigned kernels_stamp;
	/* the loading screen's hold: its settings (the longest, 0 none; the
	bake's GPU time a frame meanwhile), whether one is under way, its
	beginning and the last time the bake made progress (nanoseconds), that
	progress, and the lattice whose hold was let go of unsettled (its
	making's number: none again for it) */
	float hold_most, hold_ms;
	int holding, hold_scene_waits;
	uint64_t hold_began, hold_moved;
	double hold_done;
	uint64_t hold_dropped, hold_said, hold_asked;
	/* (the hold answered whole since it began: a BSP switched to ends its
	wait at that answer, its frames shown from the next; xgpu_vulkan_lt2_
	bake_holding) */
	int hold_whole;
	/* (letting go: the hold's end decided, its answer held until lt2's light
	is whole again (lt2_bake_hold_light); when it was last asked; since when
	the light has been waited for (0 not)) */
	int letting;
	uint64_t letting_asked, light_waited;
} bake;

static uint32_t lamp_words[LT2_BAKE_LAMP_WORDS];
static float (*self_lit)[16];
static int self_lit_room;
/* the glows' list (xgpu_vulkan_rt_store_glows' records) and each one's
measure: its drawn emission (rgb, linear), area, and what it shows (rgb,
its lightmap's light in) */
static float glow_list[LT2_BAKE_GLOWS_MOST][16];
static float glow_drawn[LT2_BAKE_GLOWS_MOST][8];
/* the structure's additive triangles' jobs (xgpu_vulkan_rt_store_still_glows'),
from glow_list's bake.glow_senv on */
static uint32_t glow_jobs[LT2_BAKE_GLOWS_MOST][4];
/* (lt2_bake_glows_decide) each glow's light (its drawn radiance x
LT2_BAKE_GLOW_EMISSION x its glow_light x its emission_scale), whether it is lit (it
outshines its lamp's), and the file lamps a glow outshines */
static float glow_light[LT2_BAKE_GLOWS_MOST][3];
static unsigned char glow_lit[LT2_BAKE_GLOWS_MOST];
/* each lit glow's lamp it takes the place of, its light over the glow's (luminance; 0 none): the lightmap holds that
lamp's light, so the anchor's ratio counts the glow's light so scaled as the lightmap's (lt/lt2_bake_power.comp) */
static float glow_replaced[LT2_BAKE_GLOWS_MOST];
static float lamp_replaced[LT2_BAKE_GLOWS_MOST * 2];
/* (each of the level's light sources' triangles: emitter_room of them, the
set's count) */
static unsigned char *emitter_outshone;
static int emitter_room;
/* the still objects' glowing triangles (xgpu_vulkan_rt_store_object_glows'
records) and each one's drawn emission (rgb, linear; w 1 measured) */
/* (as many as are listed: object_glow_room) */
static float (*object_glow_list)[16];
static float (*object_glow_drawn)[4];
static int object_glow_room;
#define LT2_BAKE_OBJECT_GLOW_OBJECTS 4096
static uint32_t object_glow_handles[LT2_BAKE_OBJECT_GLOW_OBJECTS];
static float object_glow_boxes[LT2_BAKE_OBJECT_GLOW_OBJECTS][2][3];
static float object_glow_powers[LT2_BAKE_OBJECT_GLOW_OBJECTS];
/* the still set a whole bake began with (what its file keeps), and the one
a file read was baked with */
static struct lt2_bake_file_still baked_set[LT2_BAKE_STILL_MOST], file_set[LT2_BAKE_STILL_MOST],
	read_set[LT2_BAKE_STILL_MOST];
static uint32_t baked_set_count, file_set_count, read_set_count;
/* (the lattice file_set is of: its making's number) */
static uint64_t file_set_made;

/* the file's texels read on a thread of their own (the render thread
uploads them once it is done): the open file, the words (the pack image's
size, its tail zeros) and the bytes to read */
static struct
{
	pthread_mutex_t lock;
	pthread_t thread;
	int running, done, ok;
	FILE *file;
	uint32_t *words;
	size_t bytes;
	uint32_t height;
	char path[1200];
} loader = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* a whole bake's file written on a thread of its own, from its readback
(one at a time) */
struct lt2_bake_saving
{
	struct xgpu_vulkan_readback *readback;
	struct lt2_bake_file_header header;
	struct lt2_bake_file_still *set;
	char path[1200];
};

static struct
{
	pthread_mutex_t lock;
	pthread_t thread;
	int running, done;
} saver = { .lock = PTHREAD_MUTEX_INITIALIZER };

/* ---------- settings */

static uint32_t lt2_bake_setting(const char *name, uint32_t fallback, uint32_t least, uint32_t most)
{
	const char *given = getenv(name);
	long value;

	if (!given || !*given)
		return fallback;
	value = strtol(given, NULL, 10);
	return value < (long)least ? least : value > (long)most ? most : (uint32_t)value;
}

static void lt2_bake_settings(void)
{
	const char *given;

	if (bake.read)
		return;
	bake.read = 1;
	bake.texels_most = lt2_bake_setting("HALO_LT2_BAKE_TEXELS", LT2_BAKE_TEXELS, 1u << 16, 1u << 22);
	given = getenv("HALO_LT2_AUDIT");
	if (given && *given)
	{
		snprintf(bake.audit_dir, sizeof(bake.audit_dir), "%s", given);
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: audited into %s (HALO_LT2_AUDIT)", bake.audit_dir);
	}
	bake.samples = lt2_bake_setting("HALO_LT2_BAKE_SAMPLES", LT2_BAKE_SAMPLES, 16u, 1u << 16);
	bake.slice_least = LT2_BAKE_SLICE_LEAST;
	bake.slice_most = LT2_BAKE_SLICE_MOST;
	bake.slice = (float)lt2_bake_setting("HALO_LT2_BAKE_SLICE", LT2_BAKE_SLICE, LT2_BAKE_SLICE_LEAST,
		LT2_BAKE_SLICE_MOST);
	given = getenv("HALO_LT2_ANCHOR");
	bake.anchor_on = !(given && *given && atoi(given) == 0);
	given = getenv("HALO_LT2_SUN_CAP");
	bake.sun_cap = !(given && *given && atoi(given) == 0);
	given = getenv("HALO_LT2_QUAD_MERGE");
	bake.quad_merge = !(given && *given && atoi(given) == 0);
	host_logf(HOST_LOG_INFO, "vulkan: lt2 still: anchored to the lightmaps %s (HALO_LT2_ANCHOR)",
		bake.anchor_on ? "on" : "off");
	given = getenv("HALO_LT2_REMASTER");
	bake.remaster = !(given && *given && atoi(given) == 0);
	host_logf(HOST_LOG_INFO, "vulkan: lt2: the Remaster's terms (the glows' light) %s (HALO_LT2_REMASTER)",
		bake.remaster ? "on" : "off");
	given = getenv("HALO_LT2_GLOW_EMISSION");
	bake.glow_emission = given && atof(given) > 0.0 ? (float)atof(given) : LT2_BAKE_GLOW_EMISSION;
	given = getenv("HALO_LT2_GLOW_BACK");
	bake.glow_back = given && *given && atof(given) >= 0.0 ? (float)atof(given) : LT2_BAKE_GLOW_BACK;
	given = getenv("HALO_LT2_GLOW_LIFT");
	bake.glow_lift = given && atof(given) > 0.0 ? (float)atof(given) : LT2_BAKE_GLOW_LIFT;
	host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: lit at their drawn radiance x%.3g (HALO_LT2_GLOW_EMISSION) x their glow_light, %.3g of "
		"it thrown back onto their mounts from %.3g wu off (HALO_LT2_GLOW_BACK, HALO_LT2_GLOW_LIFT)",
		(double)bake.glow_emission, (double)bake.glow_back, (double)bake.glow_lift);
	given = getenv("HALO_LT2_BAKE_MS");
	bake.budget_ms = given && atof(given) > 0.0 ? (float)atof(given) : LT2_BAKE_BUDGET_MS;
	given = getenv("HALO_LT2_BAKE_FRAME_MS");
	bake.frame_ms = given && atof(given) > 0.0 ? (float)atof(given) : LT2_BAKE_FRAME_MS;
	given = getenv("HALO_LT2_BAKE_HOLD");
	bake.hold_most = given && *given ? (float)atof(given) : LT2_BAKE_HOLD_SECONDS;
	given = getenv("HALO_LT2_BAKE_HOLD_MS");
	bake.hold_ms = given && atof(given) > 0.0 ? (float)atof(given) : LT2_BAKE_HOLD_MS;
	given = getenv("HALO_LT2_BAKE_BY_WORK");
	bake.by_work = (given && *given && atoi(given) != 0) || xgpu_vulkan_lt2_clock_stepped();
	if (bake.by_work)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: sliced by work, not by the GPU's time (the same frames bake "
			"the same)");
}

/* the still buffers bound (lt/lt2_still.glsl's texels, lt/lt2_bake.glsl's
lamps): the bake under way's for the bake's own work (baking), else the
bake shown where one is held apart, the readers' */
static void lt2_bake_bind(struct xgpu_vulkan_lt2_frame *frame, int baking)
{
	int shown = !baking && bake.shown_held;

	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL, shown ? bake.texels_shown : bake.texels);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, shown ? bake.lamps_shown : bake.lamps);
}

static void lt2_bake_alpha_and_power(int *alpha, int *power)
{
	*alpha = bake.alpha_made && bake.alpha_serial == bake.serial;
	*power = bake.power_made && bake.power_serial == bake.serial;
}

/* a bake done (whole, its file's light frozen, its glows' share and its
suns apart made, nothing more under way): copied to the bake shown, which
the readers read from the next work on; once a bake */
static void lt2_bake_show(struct xgpu_vulkan_lt2_frame *frame)
{
	int alpha, power;

	if (bake.state != LT2_BAKE_WHOLE || bake.list_mode || bake.refreeze || bake.loading ||
		(bake.shown_held && bake.shown_serial == bake.serial))
		return;
	lt2_bake_alpha_and_power(&alpha, &power);
	if (bake.anchor_on && (!alpha || (bake.remaster && !power)))
		return;
	if (!xgpu_vulkan_lt2_copy(frame, bake.texels, bake.texels_shown, bake.texels_bytes) ||
		!xgpu_vulkan_lt2_copy(frame, bake.lamps, bake.lamps_shown, bake.lamps_bytes))
		return;
	if (!bake.shown_held)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: shown (a bake under way from now on is not, till it is done)");
	bake.shown_held = 1;
	bake.shown_serial = bake.serial;
	bake.shown_alpha = alpha;
	bake.shown_power = power;
}

/* ---------- hashing (FNV-1a, two bases: the key's 128 bits) */

static void lt2_bake_hash(uint64_t hash[2], const void *bytes, size_t size)
{
	const unsigned char *at = bytes;
	size_t k;

	for (k = 0; k < size; k++)
	{
		hash[0] = (hash[0] ^ at[k]) * 0x100000001b3ull;
		hash[1] = (hash[1] ^ at[k]) * 0x100000001b3ull;
	}
}

static void lt2_bake_hash_start(uint64_t hash[2])
{
	hash[0] = 0xcbf29ce484222325ull;
	hash[1] = 0x84222325cbf29ce4ull;
}

/* ---------- the lamps (lt/lt2_bake.glsl's buffer) */

static float lt2_bake_luminance(const float c[3])
{
	return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

static void lt2_bake_put(uint32_t at, float value)
{
	memcpy(&lamp_words[at], &value, sizeof(value));
}

static float lt2_bake_get(uint32_t at)
{
	float value;

	memcpy(&value, &lamp_words[at], sizeof(value));
	return value;
}

/* a triangle lamp (its first corner, its edges wound so their cross is its
lit side, its radiance); FALSE no room or no light */
static int lt2_bake_triangle(const float c0[3], const float e1[3], const float e2[3], const float radiance[3])
{
	uint32_t at = LT2_BAKE_LAMPS_AT + bake.lamp_count * 16u, k;
	float cross[3], area, power;

	if (bake.lamp_count >= LT2_BAKE_LAMPS_MOST)
	{
		static int said;

		if (!said++)
			host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: the lamps' room full (%d, LT2_BAKE_LAMPS_MOST: the near "
				"list's 16-bit index): the rest give no light", LT2_BAKE_LAMPS_MOST);
		return 0;
	}
	cross[0] = e1[1] * e2[2] - e1[2] * e2[1];
	cross[1] = e1[2] * e2[0] - e1[0] * e2[2];
	cross[2] = e1[0] * e2[1] - e1[1] * e2[0];
	area = 0.5f * sqrtf(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
	power = lt2_bake_luminance(radiance) * area * 3.14159265f;
	if (!(power > 1.0e-4f) || !isfinite(power))
		return 0;
	for (k = 0; k < 3; k++)
	{
		lt2_bake_put(at + k, c0[k]);
		lt2_bake_put(at + 4u + k, e1[k]);
		lt2_bake_put(at + 8u + k, e2[k]);
		lt2_bake_put(at + 12u + k, radiance[k]);
	}
	lamp_words[at + 3u] = LT2_BAKE_LAMP_TRIANGLE;
	lt2_bake_put(at + 7u, area);
	lt2_bake_put(at + 11u, 0.0f);
	lt2_bake_put(at + 15u, power);
	bake.lamp_count++;
	return 1;
}

static void lt2_bake_tag_animated_triangle(const float g[16])
{
	uint32_t t = 0u, extra;

	if (!bake.lamp_count)
		return;
	memcpy(&t, g + 3, sizeof(t));
	extra = xgpu_vulkan_rt_animated_emitter_kind(t, g + 4, g + 8);
	if (extra)
		lamp_words[LT2_BAKE_LAMPS_AT + (bake.lamp_count - 1u) * 16u + 3u] |= extra;
}

/* a sun (its unit direction toward it, its disk's angular diameter, its
power: the old light pass's sun rows), into the header's next */
static void lt2_bake_sun(const float forward[3], const float up[3], const float left[3], float diameter,
	const float power[3], float reach)
{
	uint32_t suns = lamp_words[1], at = 4u + suns * 16u, k;

	if (suns >= LT2_BAKE_SUNS || !(lt2_bake_luminance(power) > 0.0f))
		return;
	for (k = 0; k < 3; k++)
	{
		lt2_bake_put(at + k, forward[k]);
		lt2_bake_put(at + 4u + k, power[k]);
		lt2_bake_put(at + 8u + k, up[k]);
		lt2_bake_put(at + 12u + k, left[k]);
	}
	lt2_bake_put(at + 3u, cosf(0.5f * diameter));
	/* (its rays' reach, for the key: the kernels read lane D's row's) */
	lt2_bake_put(at + 7u, reach);
	lamp_words[1] = suns + 1u;
}

/* lane D's still lights (point, spot and panel lights the game classed
still and never seen to change): each a record naming its index in lane
D's list, which the bake's kernel reads and evaluates with lane D's own
functions (lt/lt2_lights.glsl: its units, falloff, cone, window and gel),
drawn by its colour's luminance over the sphere */
static void lt2_bake_still_lights(void)
{
	const struct xgpu_vulkan_lt2_light *lights = NULL;
	int count = xgpu_vulkan_lt2_lights_still(&lights), index;

	/* The CPU snapshot starts with the suns. The shader's lt2_still_row(0)
	is the first local light; it samples the suns separately. */
	while (count > 0 && lights->axis[3] == LT2_LIGHT_SUN)
	{
		lights++;
		count--;
	}
	for (index = 0; lights && index < count && bake.lamp_count < LT2_BAKE_LAMPS_MOST; index++)
	{
		uint32_t at = LT2_BAKE_LAMPS_AT + bake.lamp_count * 16u;
		float power = lt2_bake_luminance(lights[index].colour) * 4.0f * 3.14159265f;

		if (!(power > 0.0f) || !isfinite(power))
			continue;
		memset(&lamp_words[at], 0, sizeof(uint32_t) * 16u);
		lamp_words[at + 3u] = LT2_BAKE_LAMP_STILL;
		lamp_words[at + 4u] = (uint32_t)index;
		lt2_bake_put(at + 15u, power);
		bake.lamp_count++;
	}
}

/* a sky light of the tag's that the lightmap tool lit the level with as
sky, not as a sun: the dome (its outdoor ambient) and the wide fills, lit
live (lane D's lt2_sky_stand_in, which leaves them out of its suns and so
out of lane F's direct light: their light is the bake's gather alone) */
static int lt2_bake_sky_light(const struct xgpu_stream_lt_light *light)
{
	return (light->flags & XGPU_LT_LIGHT_REAL_SKY) &&
		((light->flags & XGPU_LT_LIGHT_SKY_DOME) || light->angular_diameter >= LT_SKY_FILL_NARROWEST);
}

/* the suns of the light list, as the old pass's sun rows take them
(xgpu_vulkan_lt.c's lt_table): its directional records the lightmap lit
directly, for the key alone (the kernels read lane D's suns); and the sky's
lights (lt2_bake_sky_light), which the kernels read as the sky's radiance
along a ray that leaves the scene (lt/lt2_sky_tag.glsl; lane G's probes'
too): each
its axis toward it and the cosine of its half angle (the dome's -2: the whole
sphere, the tool's uniform sky, below the horizon the ground in front of
it), its radiance (its power over its power scale, lt_lights_build.c's
lt_sky_light_scale: the dome's 1, a fill's sin^2 of its half angle, so its
disk's radiance is the tag's colour times power) and the chance a fill's
draw takes it (its share of the fills' light, power's luminance; the dome's
0: the cosine ray samples it as well as any draw would) */
static void lt2_bake_list_suns(void)
{
	const struct xgpu_stream_lt_light *list;
	int listed = 0, index;
	uint32_t skies = 0, k;
	float fills = 0.0f;

	list = xgpu_vulkan_lt_lights(xgpu_vulkan_lt_lights_window(), &listed, NULL);
	for (index = 0; list && index < listed; index++)
	{
		const struct xgpu_stream_lt_light *light = &list[index];

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL || !(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT))
			continue;
		if (lt2_bake_sky_light(light))
		{
			uint32_t at = LT2_BAKE_SKY_AT + skies * 8u;
			int dome = (light->flags & XGPU_LT_LIGHT_SKY_DOME) != 0;
			float scale = light->power_scale, along = 0.0f;

			if (skies >= LT2_BAKE_SKY_MOST || !(scale > 0.0f) || !(lt2_bake_luminance(light->power) > 0.0f) ||
				!isfinite(lt2_bake_luminance(light->power) / scale))
				continue;
			for (k = 0; k < 3; k++)
				along += light->forward[k] * light->forward[k];
			if (!dome && !(along > 0.0f))
				continue;
			along = dome ? 1.0f : 1.0f / sqrtf(along);
			for (k = 0; k < 3; k++)
			{
				lt2_bake_put(at + k, light->forward[k] * along);
				lt2_bake_put(at + 4u + k, light->power[k] / scale);
			}
			lt2_bake_put(at + 3u, dome ? -2.0f : cosf(0.5f * light->angular_diameter));
			lt2_bake_put(at + 7u, dome ? 0.0f : lt2_bake_luminance(light->power));
			if (!dome)
				fills += lt2_bake_luminance(light->power);
			skies++;
			continue;
		}
		lt2_bake_sun(light->forward, light->up, light->left, light->angular_diameter, light->power, light->range);
	}
	for (k = 0; k < skies; k++)
	{
		uint32_t at = LT2_BAKE_SKY_AT + k * 8u + 7u;

		lt2_bake_put(at, fills > 0.0f ? lt2_bake_get(at) / fills : 0.0f);
	}
	lamp_words[3] = skies;
}

/* the lamps' alias table (Walker; Vose's making), after the lamps */
static void lt2_bake_alias(void)
{
	uint32_t count = bake.lamp_count, alias_at = LT2_BAKE_LAMPS_AT + count * 16u, k, small_count = 0, large_count = 0;
	uint32_t *small, *large;
	float *scaled, total = 0.0f;

	lt2_bake_put(2u, 0.0f);
	if (!count)
		return;
	small = malloc(sizeof(uint32_t) * count);
	large = malloc(sizeof(uint32_t) * count);
	scaled = malloc(sizeof(float) * count);
	if (!small || !large || !scaled)
	{
		free(small);
		free(large);
		free(scaled);
		bake.lamp_count = 0;
		lamp_words[0] = 0;
		return;
	}
	for (k = 0; k < count; k++)
		total += lt2_bake_get(LT2_BAKE_LAMPS_AT + k * 16u + 15u);
	for (k = 0; k < count; k++)
	{
		scaled[k] = lt2_bake_get(LT2_BAKE_LAMPS_AT + k * 16u + 15u) / total * (float)count;
		if (scaled[k] < 1.0f)
			small[small_count++] = k;
		else
			large[large_count++] = k;
	}
	while (small_count && large_count)
	{
		uint32_t less = small[--small_count], more = large[--large_count];

		lt2_bake_put(alias_at + 2u * less, scaled[less]);
		lamp_words[alias_at + 2u * less + 1u] = more;
		scaled[more] = scaled[more] + scaled[less] - 1.0f;
		if (scaled[more] < 1.0f)
			small[small_count++] = more;
		else
			large[large_count++] = more;
	}
	while (large_count)
	{
		uint32_t k_left = large[--large_count];

		lt2_bake_put(alias_at + 2u * k_left, 1.0f);
		lamp_words[alias_at + 2u * k_left + 1u] = k_left;
	}
	while (small_count)
	{
		uint32_t k_left = small[--small_count];

		lt2_bake_put(alias_at + 2u * k_left, 1.0f);
		lamp_words[alias_at + 2u * k_left + 1u] = k_left;
	}
	free(small);
	free(large);
	free(scaled);
	lt2_bake_put(2u, total);
}

/* the glows (the Remaster's, #1785): Bungie's lightmap tool lit a glowing
surface by its radiosity power alone (power x colour / pi), whatever it
draws: a self-illuminated shader with none gave no light, and one drawn far
brighter than its power (b40's energy column: power 3, drawn as bright as
the strips of power 40) little. The rule here is what it draws: every
self-lit structure surface (a self-illuminated environment shader's, and
the structure's additive surfaces the traced mesh leaves out, world_rt.c's
structure glows) emits the higher of its lamp's light (the tool's: its
self-illuminated lamp's, or its file lamp's, lt_emitters.c's) and its drawn
radiance times LT2_BAKE_GLOW_EMISSION times its material's glow_light and emission_scale
(port/assets/rt/materials.toml: a glow that looks wrong set there, with its
reason); one lit so is a glow, apart from the anchor, its lamp left out
(lt2_bake_glows_decide). Once a lattice: the triangles listed
(xgpu_vulkan_rt_store_glows, _store_still_glows), what each draws measured
on the GPU (lt/lt2_glow_measure.comp, its material's evaluation;
lt/lt2_bake_glow_draw.comp, its glow's draw; linear) and read back a frame
or two later; then the lamps made again with them (lt2_bake_lamps_make).
The BSP's lamp ratio (each lamp shader's radiance over what it draws, their
median) is logged beside them, for reference only. */
static int lt2_bake_run(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t first, uint32_t count,
	uint32_t flags, uint32_t extra, int written);

/* A successful dispatch owns its mapped job buffer through this submission,
even when another kind of job in the same measurement cannot dispatch. */
static int lt2_bake_glow_run(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t count,
	struct xgpu_vulkan_buffer *buffer, uint64_t *serial)
{
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, buffer);
	if (!lt2_bake_run(frame, kernel, 0u, count, 0u, 0u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL + 2)))
		return 0;
	*serial = xgpu_vulkan_serial();
	return 1;
}

static int lt2_bake_glow_busy(uint64_t serial)
{
	return serial && serial > xgpu_vulkan_completed();
}

static void lt2_bake_glow_code(uint64_t hash[2], int object_glows);
static int lt2_bake_folder(char *folder, size_t size);

static float lt2_bake_wait_limit(float fallback)
{
	return bake.sources_only && !bake.by_work ? LT2_BAKE_SOURCES_WAIT_SECONDS : fallback;
}

static unsigned long lt2_bake_pid(void)
{
#ifdef _WIN32
	return (unsigned long)_getpid();
#else
	return (unsigned long)getpid();
#endif
}

static int lt2_bake_atomic_rename(const char *tmp, const char *path)
{
#ifdef _WIN32
	remove(path);
#endif
	if (!rename(tmp, path))
		return 1;
	remove(tmp);
	return 0;
}

static void lt2_bake_glows_key(uint64_t key[2], uint32_t flags)
{
	static unsigned char senv_seen[XGPU_WORLD_RT_MATERIALS];
	static uint32_t senv_touched[XGPU_WORLD_RT_MATERIALS];
	uint32_t meta[5] = { LT2_GLOWS_S_VERSION, flags, (uint32_t)bake.glow_count, (uint32_t)bake.glow_senv,
		(uint32_t)bake.glow_still };
	uint32_t touched = 0;
	int index;

	lt2_bake_hash_start(key);
	lt2_bake_hash(key, meta, sizeof(meta));
	lt2_bake_hash(key, bake.geometry, sizeof(bake.geometry));
	for (index = 0; index < bake.glow_senv; index++)
	{
		uint32_t mat;

		memcpy(&mat, &glow_list[index][11], sizeof(mat));
		if (mat < XGPU_WORLD_RT_MATERIALS && !senv_seen[mat])
		{
			senv_seen[mat] = 1;
			senv_touched[touched++] = mat;
			xgpu_vulkan_rt_store_material_glow_hash(mat, key, xgpu_vulkan_rt_texture_slot_hash);
		}
	}
	for (index = 0; index < (int)touched; index++)
		senv_seen[senv_touched[index]] = 0;
	for (index = 0; index < bake.glow_still; index++)
	{
		uint32_t mat;

		memcpy(&mat, &glow_list[bake.glow_senv + index][11], sizeof(mat));
		xgpu_vulkan_rt_store_glow_draw_hash(glow_jobs[index][0], glow_jobs[index][1], glow_jobs[index][2],
			glow_jobs[index][3], mat, key, xgpu_vulkan_rt_texture_slot_hash);
	}
	lt2_bake_glow_code(key, 0);
}

/* Small in-memory per-BSP LRU cache of measured structure glows so revisiting a
BSP (e.g. crossing a BSP seam back and forth) restores bake.glows_measured = 1
synchronously on Frame 0 without disk I/O or a 1-frame GPU readback blackout. */
#define LT2_GLOWS_MEM_CACHE 8

struct lt2_glows_mem_entry
{
	int valid;
	uint64_t stamp;
	uint64_t key[2];
	uint32_t flags;
	int glow_count, glow_senv, glow_still;
	float glow_ratio;
	float (*drawn)[8];
	int capacity;
};

static struct lt2_glows_mem_entry glows_mem_cache[LT2_GLOWS_MEM_CACHE];
static uint64_t glows_mem_stamp;

static int lt2_bake_glows_mem_load(const uint64_t key[2], uint32_t flags)
{
	int i;

	if (bake.glow_count <= 0)
		return 0;
	for (i = 0; i < LT2_GLOWS_MEM_CACHE; i++)
	{
		struct lt2_glows_mem_entry *e = &glows_mem_cache[i];

		if (e->valid && e->flags == flags && e->key[0] == key[0] && e->key[1] == key[1] &&
			e->glow_count == bake.glow_count && e->glow_senv == bake.glow_senv &&
			e->glow_still == bake.glow_still && e->drawn)
		{
			memcpy(glow_drawn, e->drawn, (size_t)bake.glow_count * sizeof(glow_drawn[0]));
			bake.glow_ratio = e->glow_ratio;
			e->stamp = ++glows_mem_stamp;
			return 1;
		}
	}
	return 0;
}

static void lt2_bake_glows_mem_save(const uint64_t key[2], uint32_t flags)
{
	int i, slot = 0;
	uint64_t oldest = UINT64_MAX;
	struct lt2_glows_mem_entry *e;

	if (bake.glow_count <= 0)
		return;
	for (i = 0; i < LT2_GLOWS_MEM_CACHE; i++)
	{
		if (glows_mem_cache[i].valid && glows_mem_cache[i].flags == flags &&
			glows_mem_cache[i].key[0] == key[0] && glows_mem_cache[i].key[1] == key[1])
		{
			slot = i;
			break;
		}
		if (!glows_mem_cache[i].valid)
		{
			slot = i;
			oldest = 0;
		}
		else if (glows_mem_cache[i].stamp < oldest)
		{
			oldest = glows_mem_cache[i].stamp;
			slot = i;
		}
	}
	e = &glows_mem_cache[slot];
	if (e->capacity < bake.glow_count)
	{
		float (*grown)[8] = realloc(e->drawn, (size_t)bake.glow_count * sizeof(glow_drawn[0]));

		if (!grown)
			return;
		e->drawn = grown;
		e->capacity = bake.glow_count;
	}
	memcpy(e->drawn, glow_drawn, (size_t)bake.glow_count * sizeof(glow_drawn[0]));
	e->key[0] = key[0];
	e->key[1] = key[1];
	e->flags = flags;
	e->glow_count = bake.glow_count;
	e->glow_senv = bake.glow_senv;
	e->glow_still = bake.glow_still;
	e->glow_ratio = isfinite(bake.glow_ratio) && bake.glow_ratio >= 0.0f ? bake.glow_ratio : 0.0f;
	e->stamp = ++glows_mem_stamp;
	e->valid = 1;
}

static int lt2_bake_glows_cache_load(const uint64_t key[2], uint32_t flags)
{
	char folder[1024], path[1100];
	struct lt2_glows_s_header hdr;
	FILE *file;
	size_t bytes = (size_t)bake.glow_count * sizeof(glow_drawn[0]);
	float (*buf)[8];
	uint64_t check[2];
	int i, j, ok = 0;

	if (bake.glow_count <= 0 || !lt2_bake_folder(folder, sizeof(folder)))
		return 0;
	snprintf(path, sizeof(path), "%s/glows_s_%016llx%016llx.bin", folder,
		(unsigned long long)key[0], (unsigned long long)key[1]);
	file = fopen(path, "rb");
	if (!file)
		return 0;
	if (fread(&hdr, sizeof(hdr), 1, file) != 1 ||
		memcmp(hdr.magic, LT2_GLOWS_S_MAGIC, 8) || hdr.version != LT2_GLOWS_S_VERSION ||
		hdr.endian != LT2_GLOWS_ENDIAN || hdr.glow_count != (uint32_t)bake.glow_count ||
		hdr.glow_senv != (uint32_t)bake.glow_senv || hdr.glow_still != (uint32_t)bake.glow_still ||
		hdr.flags != flags || hdr.key[0] != key[0] || hdr.key[1] != key[1] ||
		!isfinite(hdr.glow_ratio) || hdr.glow_ratio < 0.0f)
	{
		fclose(file);
		return 0;
	}
	buf = malloc(bytes);
	if (buf && fread(buf, 1, bytes, file) == bytes && fgetc(file) == EOF)
	{
		lt2_bake_hash_start(check);
		lt2_bake_hash(check, buf, bytes);
		if (check[0] == hdr.payload_hash[0] && check[1] == hdr.payload_hash[1])
		{
			ok = 1;
			for (i = 0; ok && i < bake.glow_count; i++)
				for (j = 0; j < 8; j++)
					if (!isfinite(buf[i][j]))
					{
						ok = 0;
						break;
					}
		}
	}
	fclose(file);
	if (ok)
	{
		memcpy(glow_drawn, buf, bytes);
		bake.glow_ratio = hdr.glow_ratio;
	}
	free(buf);
	return ok;
}

static void lt2_bake_glows_cache_save(const uint64_t key[2], uint32_t flags)
{
	static uint32_t seq;
	char folder[1024], path[1100], tmp[1160];
	struct lt2_glows_s_header hdr;
	size_t bytes = (size_t)bake.glow_count * sizeof(glow_drawn[0]);
	FILE *file;
	int i, j, ok;

	if (bake.glow_count <= 0 || !lt2_bake_folder(folder, sizeof(folder)))
		return;
	for (i = 0; i < bake.glow_count; i++)
		for (j = 0; j < 8; j++)
			if (!isfinite(glow_drawn[i][j]))
				glow_drawn[i][j] = 0.0f;
	memset(&hdr, 0, sizeof(hdr));
	memcpy(hdr.magic, LT2_GLOWS_S_MAGIC, 8);
	hdr.version = LT2_GLOWS_S_VERSION;
	hdr.endian = LT2_GLOWS_ENDIAN;
	hdr.glow_count = (uint32_t)bake.glow_count;
	hdr.glow_senv = (uint32_t)bake.glow_senv;
	hdr.glow_still = (uint32_t)bake.glow_still;
	hdr.flags = flags;
	hdr.key[0] = key[0];
	hdr.key[1] = key[1];
	lt2_bake_hash_start(hdr.payload_hash);
	lt2_bake_hash(hdr.payload_hash, glow_drawn, bytes);
	hdr.glow_ratio = isfinite(bake.glow_ratio) && bake.glow_ratio >= 0.0f ? bake.glow_ratio : 0.0f;
	snprintf(path, sizeof(path), "%s/glows_s_%016llx%016llx.bin", folder,
		(unsigned long long)key[0], (unsigned long long)key[1]);
	snprintf(tmp, sizeof(tmp), "%s.tmp.%lu.%u", path, lt2_bake_pid(), ++seq);
	file = fopen(tmp, "wb");
	if (!file)
		return;
	ok = fwrite(&hdr, sizeof(hdr), 1, file) == 1 && fwrite(glow_drawn, 1, bytes, file) == bytes;
	if (!fclose(file) && ok)
		(void)lt2_bake_atomic_rename(tmp, path);
	else
		remove(tmp);
}

/* Synchronous pre-check called from xgpu_vulkan_lt2_bake_begin() BEFORE
lt2_bake_lamps_make(): populates glow_list for the new BSP and immediately
restores bake.glows_measured = 1 from the in-memory LRU or disk cache so
Frame 0 uploads the full glow lamp set with zero 1-frame blackout. On a cold
first-ever BSP visit, leaves glow_list populated for provisional Frame-0 lamps
while lt2_bake_glows() runs the GPU measurement on the same frame. */
static void lt2_bake_glows_try_preload(void)
{
	uint32_t cache_flags = bake.sources_only ? 1u : 0u;
	uint64_t cache_key[2];
	uint32_t last_mat = 0xFFFFFFFFu, last_at = 0xFFFFFFFFu, last_cnt = 0u;
	int index;

	if (!bake.made || bake.state == LT2_BAKE_NONE || bake.glows_measured ||
		bake.glows_made == bake.made || lt2_bake_glow_busy(bake.glow_serial))
		return;
	bake.glow_count = xgpu_vulkan_rt_store_glows(glow_list, LT2_BAKE_GLOWS_MOST);
	if (bake.glow_count > LT2_BAKE_GLOWS_MOST)
		bake.glow_count = LT2_BAKE_GLOWS_MOST;
	bake.glow_senv = bake.glow_count;
	bake.glow_still = xgpu_vulkan_rt_store_still_glows(glow_list + bake.glow_senv, glow_jobs,
		LT2_BAKE_GLOWS_MOST - bake.glow_senv);
	if (bake.glow_still > LT2_BAKE_GLOWS_MOST - bake.glow_senv)
		bake.glow_still = LT2_BAKE_GLOWS_MOST - bake.glow_senv;
	bake.glow_count += bake.glow_still;
	bake.glow_list_made = bake.made;
	if (!bake.glow_count)
		return;
	for (index = 0; index < bake.glow_senv; index++)
	{
		uint32_t mat;

		memcpy(&mat, &glow_list[index][11], sizeof(mat));
		if (mat == last_mat)
			continue;
		last_mat = mat;
		if (!xgpu_vulkan_rt_store_material_maps_found(mat))
			xgpu_vulkan_rt_textures_find_material(mat);
		if (!xgpu_vulkan_rt_store_material_maps_found(mat))
			return;
	}
	for (index = 0; index < bake.glow_still; index++)
	{
		if (glow_jobs[index][2] == last_at && glow_jobs[index][3] == last_cnt)
			continue;
		last_at = glow_jobs[index][2];
		last_cnt = glow_jobs[index][3];
		if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt))
			xgpu_vulkan_rt_textures_find_glows(last_at, last_cnt);
		if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt))
			return;
	}
	if (!bake.sources_only)
	{
		uint32_t pages = 0, loaded = 0;

		xgpu_vulkan_rt_store_lightmaps(&pages, &loaded);
		if (loaded < pages)
			return;
	}
	lt2_bake_glows_key(cache_key, cache_flags);
	if (lt2_bake_glows_mem_load(cache_key, cache_flags))
	{
		bake.glows_made = bake.made;
		bake.glows_measured = 1;
		bake.sources_how = "memory cache";
		bake.glow_serial = 0;
		bake.inputs = 0;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from memory cache",
			(unsigned)bake.glow_count);
		return;
	}
	if (lt2_bake_glows_cache_load(cache_key, cache_flags))
	{
		lt2_bake_glows_mem_save(cache_key, cache_flags);
		bake.glows_made = bake.made;
		bake.glows_measured = 1;
		bake.sources_how = "disk cache";
		bake.glow_serial = 0;
		bake.inputs = 0;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from disk cache",
			(unsigned)bake.glow_count);
	}
}

static void lt2_bake_glows(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t *words, *still_words;
	const uint32_t *read, *still_read;
	int index, dispatched;

	if (!bake.made || bake.state == LT2_BAKE_NONE)
		return;
	if (bake.glows_made != bake.made)
	{
		float wait_limit = lt2_bake_wait_limit(LT2_BAKE_DIFFER_SECONDS);
		uint32_t cache_flags = bake.sources_only ? 1u : 0u;
		uint64_t cache_key[2];

		if (lt2_bake_glow_busy(bake.glow_serial))
			return;
		bake.glows_made = bake.made;
		bake.glows_measured = 0;
		bake.glow_serial = 0;
		bake.glow_ratio = 0.0f;
		bake.glow_count = xgpu_vulkan_rt_store_glows(glow_list, LT2_BAKE_GLOWS_MOST);
		if (bake.glow_count > LT2_BAKE_GLOWS_MOST)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 glows: %d self-illuminated triangles, room for %d "
				"(LT2_BAKE_GLOWS_MOST): the last %d in the structure's order give no light and no ratio",
				bake.glow_count, LT2_BAKE_GLOWS_MOST, bake.glow_count - LT2_BAKE_GLOWS_MOST);
			bake.glow_count = LT2_BAKE_GLOWS_MOST;
		}
		bake.glow_senv = bake.glow_count;
		/* (then the structure's additive surfaces) */
		bake.glow_still = xgpu_vulkan_rt_store_still_glows(glow_list + bake.glow_senv, glow_jobs,
			LT2_BAKE_GLOWS_MOST - bake.glow_senv);
		if (bake.glow_still > LT2_BAKE_GLOWS_MOST - bake.glow_senv)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 glows: %d additive triangles, room for %d (LT2_BAKE_GLOWS_MOST): "
				"the rest give no light", bake.glow_still, LT2_BAKE_GLOWS_MOST - bake.glow_senv);
			bake.glow_still = LT2_BAKE_GLOWS_MOST - bake.glow_senv;
		}
		bake.glow_count += bake.glow_still;
		bake.glow_list_made = bake.made;
		/* (none yet: the hit table's materials may not be in it in the
		lattice's first frames, so looked for again, till the bake's set is
		taken as whole; in sources_only mode settle after 2 frames / 50 ms) */
		if (!bake.glow_count)
		{
			int done = (bake.sources_only && !bake.by_work) ?
				((bake.triangles > 0 && (bake.waited >= 0.05f || bake.waited_frames >= 2u)) ||
				 bake.waited >= LT2_BAKE_SOURCES_WAIT_SECONDS) :
				(bake.waited >= LT2_BAKE_DIFFER_SECONDS);

			if (!done)
				bake.glows_made = 0;
			else
			{
				bake.glows_measured = 1;
				bake.sources_how = "no glows";
				host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: the BSP has no self-illuminated or additive triangles");
			}
			return;
		}
		/* Resolve structure self-illuminated and additive glow maps on demand
		before computing the content-hashed disk cache key or dispatching. */
		{
			uint32_t last_mat = 0xFFFFFFFFu, last_at = 0xFFFFFFFFu, last_cnt = 0u;

			for (index = 0; index < bake.glow_senv; index++)
			{
				uint32_t mat;

				memcpy(&mat, &glow_list[index][11], sizeof(mat));
				if (mat == last_mat)
					continue;
				last_mat = mat;
				if (!xgpu_vulkan_rt_store_material_maps_found(mat))
					xgpu_vulkan_rt_textures_find_material(mat);
				if (!xgpu_vulkan_rt_store_material_maps_found(mat) && bake.waited < wait_limit)
				{
					bake.glows_made = 0;
					return;
				}
			}
			for (index = 0; index < bake.glow_still; index++)
			{
				if (glow_jobs[index][2] == last_at && glow_jobs[index][3] == last_cnt)
					continue;
				last_at = glow_jobs[index][2];
				last_cnt = glow_jobs[index][3];
				if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt))
					xgpu_vulkan_rt_textures_find_glows(last_at, last_cnt);
				if (!xgpu_vulkan_rt_store_glow_maps_found(last_at, last_cnt) && bake.waited < wait_limit)
				{
					bake.glows_made = 0;
					return;
				}
			}
		}
		/* (the lamps' shown radiance reads their lightmap: measured once its
		pages are loaded, or at most LT2_BAKE_DIFFER_SECONDS in; in pure PT
		sources_only mode the lightmap ratio is log-only and never used for
		lighting, so skip waiting for off-camera lightmap pages) */
		if (!bake.sources_only)
		{
			uint32_t pages = 0, loaded = 0;

			xgpu_vulkan_rt_store_lightmaps(&pages, &loaded);
			if (loaded < pages && bake.waited < LT2_BAKE_DIFFER_SECONDS)
			{
				bake.glows_made = 0;
				return;
			}
		}
		lt2_bake_glows_key(cache_key, cache_flags);
		if (lt2_bake_glows_mem_load(cache_key, cache_flags))
		{
			bake.glows_measured = 1;
			bake.sources_how = "memory cache";
			bake.inputs = 0;
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from memory cache",
				(unsigned)bake.glow_count);
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
			return;
		}
		if (lt2_bake_glows_cache_load(cache_key, cache_flags))
		{
			lt2_bake_glows_mem_save(cache_key, cache_flags);
			bake.glows_measured = 1;
			bake.sources_how = "disk cache";
			bake.inputs = 0;
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: loaded %u structure glow measurements from disk cache",
				(unsigned)bake.glow_count);
			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
			return;
		}
		bake.glow_cache_key[0] = cache_key[0];
		bake.glow_cache_key[1] = cache_key[1];
		bake.glow_cache_flags = cache_flags;
		if (!bake.glow_buffer)
			bake.glow_buffer = xgpu_vulkan_buffer_create((1u + LT2_BAKE_GLOWS_MOST * 9u) * (uint32_t)sizeof(uint32_t));
		if (!bake.glow_still_buffer)
			bake.glow_still_buffer = xgpu_vulkan_buffer_create((1u + LT2_BAKE_GLOWS_MOST * 8u) *
				(uint32_t)sizeof(uint32_t));
		words = bake.glow_buffer ? (uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_buffer) : NULL;
		still_words = bake.glow_still_buffer ? (uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_still_buffer) : NULL;
		if (!words || !still_words)
		{
			bake.glows_measured = 1;
			bake.sources_how = "fallback";
			return;
		}
		words[0] = (uint32_t)bake.glow_senv;
		for (index = 0; index < bake.glow_senv; index++)
			memcpy(&words[1 + index], &glow_list[index][3], sizeof(uint32_t));
		still_words[0] = (uint32_t)bake.glow_still;
		for (index = 0; index < bake.glow_still; index++)
			memcpy(&still_words[1 + index * 4], glow_jobs[index], sizeof(glow_jobs[index]));
		dispatched = 1;
		if (bake.glow_senv)
			dispatched = lt2_bake_glow_run(frame, "lt2_glow_measure.comp", (uint32_t)bake.glow_senv, bake.glow_buffer,
				&bake.glow_serial);
		if (dispatched && bake.glow_still)
			dispatched = lt2_bake_glow_run(frame, "lt2_bake_glow_draw.comp", (uint32_t)bake.glow_still,
				bake.glow_still_buffer, &bake.glow_serial);
		if (dispatched)
		{
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: %d self-illuminated and %d additive triangles measured",
				bake.glow_senv, bake.glow_still);
		}
		else
		{
			static int said;

			if (!said++)
				host_logf(HOST_LOG_WARN, "vulkan: lt2 glows: their measure not dispatched (%d triangles)",
					bake.glow_count);
			bake.glows_made = 0;
		}
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
		return;
	}
	if (bake.glows_measured || !bake.glow_serial || lt2_bake_glow_busy(bake.glow_serial))
		return;
	read = (const uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_buffer);
	still_read = (const uint32_t *)xgpu_vulkan_buffer_contents(bake.glow_still_buffer);
	if (!read || !still_read)
		return;
	for (index = 0; index < bake.glow_senv; index++)
		memcpy(glow_drawn[index], &read[1 + bake.glow_senv + index * 8], sizeof(glow_drawn[index]));
	/* (an additive one's: its glow's emission, its area, the same as shown,
	and whether its glow ran) */
	for (index = 0; index < bake.glow_still; index++)
	{
		float *drawn = glow_drawn[bake.glow_senv + index];

		memcpy(drawn, &still_read[1 + bake.glow_still * 4 + index * 4], sizeof(float) * 3);
		drawn[3] = glow_list[bake.glow_senv + index][7];
		memcpy(drawn + 4, drawn, sizeof(float) * 3);
		memcpy(&drawn[7], &still_read[1 + bake.glow_still * 4 + index * 4 + 3], sizeof(float));
	}
	/* (each lamp shader's ratio: its radiance's luminance over its drawn
	luminance, area weighted over its triangles; the median of the
	shaders') */
	{
		static uint32_t shader_of[LT2_BAKE_GLOWS_MOST];
		static float tool_sum[LT2_BAKE_GLOWS_MOST], drawn_sum[LT2_BAKE_GLOWS_MOST], ratios[LT2_BAKE_GLOWS_MOST];
		int shaders = 0, k, m, glows = 0;
		float glow_area = 0.0f;

		for (index = 0; index < bake.glow_count; index++)
		{
			uint32_t material;
			/* (a lamp's drawn radiance what it shows, its lightmap texel's
			light in: most of a lamp's brightness on screen is the light
			the tool gave its own surface; a glow's, its emission) */
			float area = glow_drawn[index][3], drawn = lt2_bake_luminance(glow_drawn[index] + 4);

			if (!(glow_list[index][15] > 0.0f))
			{
				glows++;
				glow_area += area > 0.0f ? area : 0.0f;
				continue;
			}
			/* (a lamp whose lightmap could not be read shows less than it does:
			left out) */
			if (!(area > 0.0f) || !(drawn > 0.0f) || !(glow_drawn[index][7] >= 0.5f))
				continue;
			memcpy(&material, &glow_list[index][11], sizeof(material));
			for (k = 0; k < shaders && shader_of[k] != material; k++)
				;
			if (k == shaders)
			{
				shader_of[shaders] = material;
				tool_sum[shaders] = drawn_sum[shaders] = 0.0f;
				shaders++;
			}
			tool_sum[k] += lt2_bake_luminance(glow_list[index] + 12) * area;
			drawn_sum[k] += drawn * area;
		}
		for (k = 0; k < shaders; k++)
		{
			float r = tool_sum[k] / drawn_sum[k];

			for (m = k; m > 0 && ratios[m - 1] > r; m--)
				ratios[m] = ratios[m - 1];
			ratios[m] = r;
		}
		bake.glow_ratio = shaders ? (shaders % 2 ? ratios[shaders / 2] :
			0.5f * (ratios[shaders / 2 - 1] + ratios[shaders / 2])) : 0.0f;
		bake.glow_ratio = isfinite(bake.glow_ratio) && bake.glow_ratio > 0.0f ? bake.glow_ratio : 0.0f;
		for (k = 0; k < shaders; k++)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: lamp %s: its radiance x area %.3g over its drawn x area %.3g, "
				"x%.3g", xgpu_vulkan_lt2_material_name(shader_of[k]), (double)tool_sum[k], (double)drawn_sum[k],
				(double)(tool_sum[k] / drawn_sum[k]));
		{
			/* (the glows' shaders: their drawn radiance (area-weighted) and area) */
			static uint32_t glow_shader[LT2_BAKE_GLOWS_MOST];
			static float glow_drawn_area[LT2_BAKE_GLOWS_MOST], glow_shader_area[LT2_BAKE_GLOWS_MOST];
			int glow_shaders = 0;

			for (index = 0; index < bake.glow_count; index++)
			{
				uint32_t material;
				float area = glow_drawn[index][3];

				if (glow_list[index][15] > 0.0f || !(area > 0.0f))
					continue;
				memcpy(&material, &glow_list[index][11], sizeof(material));
				for (k = 0; k < glow_shaders && glow_shader[k] != material; k++)
					;
				if (k == glow_shaders)
				{
					glow_shader[glow_shaders] = material;
					glow_drawn_area[glow_shaders] = glow_shader_area[glow_shaders] = 0.0f;
					glow_shaders++;
				}
				glow_drawn_area[k] += lt2_bake_luminance(glow_drawn[index]) * area;
				glow_shader_area[k] += area;
			}
			for (k = 0; k < glow_shaders; k++)
				host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: glow %s: drawn %.3g over %.1f wu^2",
					xgpu_vulkan_lt2_material_name(glow_shader[k]), (double)(glow_drawn_area[k] / glow_shader_area[k]),
					(double)glow_shader_area[k]);
		}
		if (shaders)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: the BSP's lamp ratio x%.3g (the median of %d lamp shaders' "
				"radiance over their drawn radiance, x%.3g to x%.3g; for reference: every glow is lit at its drawn "
				"radiance x%.3g); %d triangles with no lamp's light (%.1f wu^2) (the Remaster's, %s: "
				"HALO_LT2_REMASTER)", (double)bake.glow_ratio, shaders, (double)ratios[0], (double)ratios[shaders - 1],
				(double)bake.glow_emission, glows, (double)glow_area, bake.remaster ? "on" : "off");
		else
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: no self-illuminated lamp in the BSP to take a ratio from; its %d "
				"triangles with no lamp's light lit at their drawn radiance x%.3g", glows,
				(double)bake.glow_emission);
	}
	bake.glows_measured = 1;
	bake.sources_how = "measured";
	/* Persist measured BSP structure glows in memory LRU and disk cache for instant repeat loads. */
	if (bake.glow_count > 0)
	{
		lt2_bake_glows_mem_save(bake.glow_cache_key, bake.glow_cache_flags);
		lt2_bake_glows_cache_save(bake.glow_cache_key, bake.glow_cache_flags);
	}
	/* (the lamps made again with them, at the next look) */
	bake.inputs = 0;
}

/* each glow's light and whether it is lit (lt2_bake_glows): its drawn
radiance x LT2_BAKE_GLOW_EMISSION x its material's glow_light x emission_scale, lit
where that is more than its lamp's light (luminance). By kind:
- a self-illuminated environment surface (panels, strips, screens): its
  own lamp's light (the tool's: power x colour / pi, 0 none);
- an additive surface with a file lamp (radiosity power: a light card,
  b40's energy column): that lamp's (lt_emitters.c's lifted copy of the
  same triangle, its middle within LT2_BAKE_GLOW_MATCH facing the same
  way), which is then outshone (left out of the lamps);
- an additive surface with none (no power: haze, smoke and "fake light"
  cards, energy shafts): none by rule; only where materials.toml sets its
  emission_scale (authored, with a reason).
With the Remaster's terms off, or the glows not yet measured, none */
struct lt2_bake_middle
{
	float x;
	int index;
};

static int lt2_bake_middle_order(const void *a, const void *b)
{
	const struct lt2_bake_middle *p = a, *q = b;

	return p->x < q->x ? -1 : p->x > q->x ? 1 : p->index - q->index;
}

static void lt2_bake_glows_decide(const struct xgpu_vulkan_lt_emitter *emitters, int count)
{
	static struct lt2_bake_middle *order;
	static float (*middle)[3], (*facing)[3];
	static uint64_t memo_key[2];
	static int memo_valid;
	int index, lit = 0, outshone_lamps = 0, outshone_files = 0, k;
	double power = 0.0, taken = 0.0;

	count = emitters && count > 0 ? count : 0;
	if (!bake.remaster || !bake.glows_measured)
	{
		memset(glow_lit, 0, sizeof(glow_lit));
		if (emitter_outshone)
			memset(emitter_outshone, 0, (size_t)emitter_room);
		memo_valid = 0;
		return;
	}
	{
		uint64_t key[2] = { 0xcbf29ce484222325ull, 0x84222325cbf29ce4ull };
		uint64_t sig[4] = { bake.glows_made, (uint64_t)bake.glow_count, (uint64_t)count,
			(uint64_t)(bake.remaster ? 1 : 0) | ((uint64_t)(bake.sources_only ? 1 : 0) << 1) };

		lt2_bake_hash(key, sig, sizeof(sig));
		lt2_bake_hash(key, &bake.glow_emission, sizeof(bake.glow_emission));
		if (count > 0)
			lt2_bake_hash(key, emitters, (size_t)count * sizeof(emitters[0]));
		if (memo_valid && key[0] == memo_key[0] && key[1] == memo_key[1] && count <= emitter_room)
			return;
		memo_key[0] = key[0];
		memo_key[1] = key[1];
		memo_valid = 1;
	}
	memset(glow_lit, 0, sizeof(glow_lit));
	/* (room for every triangle of the set) */
	if (count > emitter_room)
	{
		int room = emitter_room ? emitter_room : 1024;
		unsigned char *outshone;
		struct lt2_bake_middle *orders;
		float (*middles)[3], (*facings)[3];

		while (room < count)
			room *= 2;
		outshone = realloc(emitter_outshone, (size_t)room);
		if (outshone)
			emitter_outshone = outshone;
		orders = realloc(order, sizeof(*orders) * (size_t)room);
		if (orders)
			order = orders;
		middles = realloc(middle, sizeof(*middles) * (size_t)room);
		if (middles)
			middle = middles;
		facings = realloc(facing, sizeof(*facings) * (size_t)room);
		if (facings)
			facing = facings;
		if (outshone && orders && middles && facings)
			emitter_room = room;
	}
	if (emitter_outshone)
		memset(emitter_outshone, 0, (size_t)emitter_room);
	if (count > emitter_room)
		count = emitter_room;
	for (index = 0; index < count; index++)
	{
		const float *c = emitters[index].corners;
		float e1[3], e2[3];

		for (k = 0; k < 3; k++)
		{
			middle[index][k] = (c[k] + c[3 + k] + c[6 + k]) / 3.0f;
			e1[k] = c[3 + k] - c[k];
			e2[k] = c[6 + k] - c[k];
		}
		facing[index][0] = e1[1] * e2[2] - e1[2] * e2[1];
		facing[index][1] = e1[2] * e2[0] - e1[0] * e2[2];
		facing[index][2] = e1[0] * e2[1] - e1[1] * e2[0];
		order[index].x = middle[index][0];
		order[index].index = index;
	}
	qsort(order, (size_t)count, sizeof(order[0]), lt2_bake_middle_order);
	for (index = 0; index < bake.glow_count; index++)
	{
		const float *g = glow_list[index];
		uint32_t material;
		float scale, light, lamp = 0.0f;
		int match = -1;

		memcpy(&material, &g[11], sizeof(material));
		scale = bake.glow_emission * xgpu_vulkan_lt2_material_glow_light(material) *
			xgpu_vulkan_lt2_material_emission_scale(material);
		for (k = 0; k < 3; k++)
			glow_light[index][k] = glow_drawn[index][k] > 0.0f && isfinite(glow_drawn[index][k]) ?
				glow_drawn[index][k] * scale : 0.0f;
		light = lt2_bake_luminance(glow_light[index]);
		if (!(light > 0.0f) || !(g[7] > 0.0f))
			continue;
		if (index < bake.glow_senv)
			lamp = g[15] > 0.0f ? lt2_bake_luminance(g + 12) : 0.0f;
		else
		{
			/* (its file lamp: the nearest lifted copy, facing its way) */
			float m[3], n[3], best = LT2_BAKE_GLOW_MATCH * LT2_BAKE_GLOW_MATCH;
			int low = 0, high = count;

			for (k = 0; k < 3; k++)
				m[k] = g[k] + (g[4 + k] + g[8 + k]) / 3.0f;
			n[0] = g[5] * g[10] - g[6] * g[9];
			n[1] = g[6] * g[8] - g[4] * g[10];
			n[2] = g[4] * g[9] - g[5] * g[8];
			while (low < high)
			{
				int mid = (low + high) / 2;

				if (order[mid].x < m[0] - LT2_BAKE_GLOW_MATCH)
					low = mid + 1;
				else
					high = mid;
			}
			for (k = low; k < count && order[k].x <= m[0] + LT2_BAKE_GLOW_MATCH; k++)
			{
				int e = order[k].index, axis;
				float d2 = 0.0f;

				for (axis = 0; axis < 3; axis++)
					d2 += (middle[e][axis] - m[axis]) * (middle[e][axis] - m[axis]);
				if (d2 < best && facing[e][0] * n[0] + facing[e][1] * n[1] + facing[e][2] * n[2] > 0.0f)
				{
					best = d2;
					match = e;
				}
			}
			if (match >= 0)
				lamp = lt2_bake_luminance(emitters[match].radiance);
			/* (none: a surface with no radiosity power, which the level never
			made a light (an energy shaft, a haze or smoke card, a "fake
			light" cone): it emits only where materials.toml says it does) */
			else if (!xgpu_vulkan_lt2_material_emission_set(material))
				continue;
		}
		/* A fixture can depict a bright lamp while lighting the room at its tag's
		radiosity power. Keep that source when the PT material requests it. */
		if (!(light > lamp) || (lamp > 0.0f && bake.sources_only && xgpu_vulkan_lt2_material_pt_uses_tag_power(material)))
			continue;
		/* (its colour its lamp's where it has one: the level's light colour
		for the shader; what it draws is clamped at white where it is
		brightest, and a bright pale blue light drawn is near white) */
		if (lamp > 0.0f)
		{
			const float *colour = match >= 0 ? emitters[match].radiance : g + 12;

			for (k = 0; k < 3; k++)
				glow_light[index][k] = colour[k] * (light / lamp);
		}
		glow_lit[index] = 1;
		glow_replaced[index] = lamp > 0.0f ? lamp / light : 0.0f;
		lit++;
		power += (double)light * g[7];
		if (index < bake.glow_senv && g[15] > 0.0f)
			outshone_lamps++;
		if (match >= 0)
		{
			emitter_outshone[match] = 1;
			outshone_files++;
			taken += (double)lamp * g[7];
		}
	}
	host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: %d of %d self-lit triangles (%d self-illuminated, %d additive) lit at "
		"their drawn radiance x%.3g, luminance x area %.4g; in the place of %d self-illuminated lamps' and %d file "
		"lamps' (%.4g)", lit, bake.glow_count, bake.glow_senv, bake.glow_still, (double)bake.glow_emission, power,
		outshone_lamps, outshone_files, taken);
	{
		/* (the lit glows' shaders that give the most light: each one's light x
		area and its colour, the light's shares in red, green and blue) */
		static uint32_t shader[LT2_BAKE_GLOWS_MOST];
		static double sum[LT2_BAKE_GLOWS_MOST][7];
		int shaders = 0, best, shown;

		for (index = 0; index < bake.glow_count; index++)
		{
			uint32_t material;

			if (!glow_lit[index])
				continue;
			memcpy(&material, &glow_list[index][11], sizeof(material));
			for (k = 0; k < shaders && shader[k] != material; k++)
				;
			if (k == shaders)
			{
				shader[shaders] = material;
				memset(sum[shaders], 0, sizeof(sum[shaders]));
				shaders++;
			}
			for (best = 0; best < 3; best++)
			{
				sum[k][best] += (double)glow_light[index][best] * glow_list[index][7];
				/* (its place: its triangles' middles weighted by their area) */
				sum[k][3 + best] += (double)(glow_list[index][best] + (glow_list[index][4 + best] +
					glow_list[index][8 + best]) / 3.0f) * glow_list[index][7];
			}
			sum[k][6] += glow_list[index][7];
		}
		for (shown = 0; shown < 8 && shown < shaders; shown++)
		{
			double most = -1.0, total;
			uint32_t keep_shader;
			double keep[7];

			best = shown;
			for (k = shown; k < shaders; k++)
				if (0.2126 * sum[k][0] + 0.7152 * sum[k][1] + 0.0722 * sum[k][2] > most)
				{
					most = 0.2126 * sum[k][0] + 0.7152 * sum[k][1] + 0.0722 * sum[k][2];
					best = k;
				}
			keep_shader = shader[shown];
			memcpy(keep, sum[shown], sizeof(keep));
			shader[shown] = shader[best];
			memcpy(sum[shown], sum[best], sizeof(keep));
			shader[best] = keep_shader;
			memcpy(sum[best], keep, sizeof(keep));
			total = sum[shown][0] + sum[shown][1] + sum[shown][2];
			host_logf(HOST_LOG_INFO, "vulkan: lt2 glows: lit %s: luminance x area %.4g, colour %.2f %.2f %.2f, "
				"area %.3g about %.1f %.1f %.1f", xgpu_vulkan_lt2_material_name(shader[shown]), most,
				total > 0.0 ? sum[shown][0] / total : 0.0, total > 0.0 ? sum[shown][1] / total : 0.0,
				total > 0.0 ? sum[shown][2] / total : 0.0, sum[shown][6], sum[shown][6] > 0.0 ? sum[shown][3] /
				sum[shown][6] : 0.0, sum[shown][6] > 0.0 ? sum[shown][4] / sum[shown][6] : 0.0, sum[shown][6] > 0.0 ?
				sum[shown][5] / sum[shown][6] : 0.0);
		}
	}
}

/* a glow's fixture: a flat light can light nothing in its own plane, so
alone a glow on a wall leaves its wall dark around it, where a real fixture
lights its wall through its housing and the air before it. Each lit glow
also throws a share of its light back onto its mount: its triangle lifted
off along its facing, turned to face back. (Every self-lit structure
surface is mounted on the structure: a decal on its wall, or the wall
itself.) */
static void lt2_bake_glow_fixture(const float g[16], const float light[3])
{
	float c0[3], n[3], length, back[3];
	int k;

	if (!(bake.glow_back > 0.0f))
		return;
	n[0] = g[5] * g[10] - g[6] * g[9];
	n[1] = g[6] * g[8] - g[4] * g[10];
	n[2] = g[4] * g[9] - g[5] * g[8];
	length = sqrtf(n[0] * n[0] + n[1] * n[1] + n[2] * n[2]);
	if (!(length > 0.0f))
		return;
	for (k = 0; k < 3; k++)
	{
		c0[k] = g[k] + n[k] / length * bake.glow_lift;
		back[k] = light[k] * bake.glow_back;
	}
	/* (its edges swapped: lit toward its mount; about the glow alone, lt/lt2_bake.glsl's LT2_BAKE_LAMP_FIXTURE) */
	/* (its kind's word's high bits its lift, in LT2_BAKE_LAMP_LIFT_UNIT: the
	glow's own plane that far behind it, which it never lights, lt/lt2_bake.glsl's) */
	if (lt2_bake_triangle(c0, g + 8, g + 4, back))
		lamp_words[LT2_BAKE_LAMPS_AT + (bake.lamp_count - 1u) * 16u + 3u] = LT2_BAKE_LAMP_FIXTURE |
			(uint32_t)(bake.glow_lift / LT2_BAKE_LAMP_LIFT_UNIT + 0.5f) << LT2_BAKE_LAMP_KIND_BITS;
}

/* the still objects' glows: an object classed still whose glow does not
change (xgpu_vulkan_rt.c's xgpu_vulkan_rt_store_object_glows: rigid
scenery, sound scenery and light fixtures on nothing, with no animation, no
device group, not named by the scripts, never seen to move) lights once, in
the bake, its glowing triangles each one of its lamps at what it draws
(measured on the GPU: its model materials' emission by
lt/lt2_bake_object_glow.comp, its additive parts' draw by
lt/lt2_bake_glow_draw.comp) times lane D's emission (LT2_BAKE_OBJECT_GLOW_
EMISSION) and its material's emission_scale, with every bounce and the
still world's shadows, at no cost a frame; lane D's 8 glows a frame are
left for the rest (xgpu_vulkan_rt_store_object_glows_baked). Listed again
where the list's hash changes (an object come, gone, demoted, or its glow
seen to change: lane D's from then), measured, the lamps made again; once
the bake is whole, it is baked again where a glow that came or went
reached (its object's light's reach, LT2_LAMP_LEAST's rule: lt2_bake_
changed's boxes). Said once a list */
#define LT2_BAKE_OBJECT_GLOW_LEAST 1.0e-3f

struct lt2_obj_glow_cache_entry
{
	uint64_t app_key[2];
	uint32_t tri_count, kind;
	float (*drawn)[4];
};

static struct
{
	int loaded;
	uint64_t bsp_key[2];
	struct lt2_obj_glow_cache_entry *entries;
	uint32_t count, capacity;
} obj_glow_cache;

struct lt2_obj_glow_group
{
	uint64_t app_key[2];
	uint32_t kind, tri_offset, tri_count, unique_index;
	int cacheable;
};

struct lt2_obj_glow_unique
{
	uint64_t app_key[2];
	uint32_t kind, tri_count, rep_group, job_first;
	int cacheable, cache_index;
};

static struct
{
	struct lt2_obj_glow_group *groups;
	uint32_t group_count;
	int *group_indices;
	struct lt2_obj_glow_unique *uniques;
	uint32_t unique_count;
} obj_glow_pending;

static void lt2_obj_glow_pending_clear(void)
{
	free(obj_glow_pending.groups);
	free(obj_glow_pending.group_indices);
	free(obj_glow_pending.uniques);
	memset(&obj_glow_pending, 0, sizeof(obj_glow_pending));
}

static void lt2_obj_glow_cache_clear(void)
{
	uint32_t i;

	for (i = 0; i < obj_glow_cache.count; i++)
		free(obj_glow_cache.entries[i].drawn);
	free(obj_glow_cache.entries);
	memset(&obj_glow_cache, 0, sizeof(obj_glow_cache));
}

static void lt2_obj_glow_cache_load(void)
{
	char folder[1024], path[1100];
	struct lt2_glows_o_header hdr;
	struct lt2_obj_glow_cache_entry *entries = NULL;
	FILE *file;
	uint64_t check[2];
	uint32_t i, j, sum_tris = 0;
	int ok = 0;

	if (obj_glow_cache.loaded && !memcmp(obj_glow_cache.bsp_key, bake.geometry, sizeof(bake.geometry)))
		return;
	lt2_obj_glow_cache_clear();
	memcpy(obj_glow_cache.bsp_key, bake.geometry, sizeof(bake.geometry));
	obj_glow_cache.loaded = 1;
	if (!lt2_bake_folder(folder, sizeof(folder)))
		return;
	snprintf(path, sizeof(path), "%s/glows_o_%016llx%016llx.bin", folder,
		(unsigned long long)bake.geometry[0], (unsigned long long)bake.geometry[1]);
	file = fopen(path, "rb");
	if (!file)
		return;
	if (fread(&hdr, sizeof(hdr), 1, file) != 1 ||
		memcmp(hdr.magic, LT2_GLOWS_O_MAGIC, 8) || hdr.version != LT2_GLOWS_O_VERSION ||
		hdr.endian != LT2_GLOWS_ENDIAN || !hdr.entry_count || hdr.entry_count > LT2_GLOWS_O_ENTRIES_MOST ||
		hdr.total_tris > LT2_GLOWS_O_TRIS_MOST ||
		hdr.bsp_key[0] != bake.geometry[0] || hdr.bsp_key[1] != bake.geometry[1])
	{
		fclose(file);
		return;
	}
	entries = calloc(hdr.entry_count, sizeof(*entries));
	if (!entries)
	{
		fclose(file);
		return;
	}
	lt2_bake_hash_start(check);
	ok = 1;
	for (i = 0; ok && i < hdr.entry_count; i++)
	{
		struct lt2_glows_o_entry_disk ed;
		size_t bytes;

		if (fread(&ed, sizeof(ed), 1, file) != 1 || !ed.tri_count || ed.kind > 1u ||
			ed.tri_count > hdr.total_tris - sum_tris)
		{
			ok = 0;
			break;
		}
		lt2_bake_hash(check, &ed, sizeof(ed));
		bytes = (size_t)ed.tri_count * sizeof(entries[i].drawn[0]);
		entries[i].app_key[0] = ed.app_key[0];
		entries[i].app_key[1] = ed.app_key[1];
		entries[i].tri_count = ed.tri_count;
		entries[i].kind = ed.kind;
		entries[i].drawn = malloc(bytes);
		if (!entries[i].drawn || fread(entries[i].drawn, 1, bytes, file) != bytes)
		{
			ok = 0;
			break;
		}
		lt2_bake_hash(check, entries[i].drawn, bytes);
		for (j = 0; j < ed.tri_count; j++)
		{
			const float *d = entries[i].drawn[j];

			if (!isfinite(d[0]) || !isfinite(d[1]) || !isfinite(d[2]) || !isfinite(d[3]))
			{
				ok = 0;
				break;
			}
		}
		sum_tris += ed.tri_count;
	}
	if (ok && (sum_tris != hdr.total_tris || fgetc(file) != EOF ||
		check[0] != hdr.payload_hash[0] || check[1] != hdr.payload_hash[1]))
		ok = 0;
	fclose(file);
	if (ok)
	{
		obj_glow_cache.entries = entries;
		obj_glow_cache.count = hdr.entry_count;
		obj_glow_cache.capacity = hdr.entry_count;
	}
	else
	{
		for (i = 0; i < hdr.entry_count; i++)
			free(entries[i].drawn);
		free(entries);
	}
}

static int lt2_obj_glow_cache_find(const uint64_t app_key[2], uint32_t kind, uint32_t tri_count)
{
	uint32_t i;

	for (i = 0; i < obj_glow_cache.count; i++)
	{
		const struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[i];

		if (e->app_key[0] == app_key[0] && e->app_key[1] == app_key[1] &&
			e->kind == kind && e->tri_count == tri_count)
			return (int)i;
	}
	return -1;
}

static void lt2_obj_glow_cache_upsert(const uint64_t app_key[2], uint32_t kind, uint32_t tri_count,
	const float (*drawn)[4])
{
	int existing;
	size_t bytes = (size_t)tri_count * sizeof(drawn[0]);
	uint32_t i, total_tris = 0;
	float (*copy)[4];

	if (!tri_count || !drawn)
		return;
	existing = lt2_obj_glow_cache_find(app_key, kind, tri_count);
	if (existing >= 0)
	{
		memcpy(obj_glow_cache.entries[existing].drawn, drawn, bytes);
		return;
	}
	if (obj_glow_cache.count >= LT2_GLOWS_O_ENTRIES_MOST)
		return;
	for (i = 0; i < obj_glow_cache.count; i++)
		total_tris += obj_glow_cache.entries[i].tri_count;
	if (tri_count > LT2_GLOWS_O_TRIS_MOST - total_tris)
		return;
	if (obj_glow_cache.count >= obj_glow_cache.capacity)
	{
		uint32_t cap = obj_glow_cache.capacity ? obj_glow_cache.capacity * 2u : 32u;
		struct lt2_obj_glow_cache_entry *grown;

		if (cap > LT2_GLOWS_O_ENTRIES_MOST)
			cap = LT2_GLOWS_O_ENTRIES_MOST;
		grown = realloc(obj_glow_cache.entries, sizeof(*grown) * cap);
		if (!grown)
			return;
		obj_glow_cache.entries = grown;
		obj_glow_cache.capacity = cap;
	}
	copy = malloc(bytes);
	if (!copy)
		return;
	memcpy(copy, drawn, bytes);
	{
		struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[obj_glow_cache.count++];

		e->app_key[0] = app_key[0];
		e->app_key[1] = app_key[1];
		e->tri_count = tri_count;
		e->kind = kind;
		e->drawn = copy;
	}
}

static void lt2_obj_glow_cache_save(void)
{
	static uint32_t seq;
	char folder[1024], path[1100], tmp[1160];
	struct lt2_glows_o_header hdr;
	FILE *file;
	uint32_t i, total_tris = 0;
	int ok;

	if (!obj_glow_cache.count || !lt2_bake_folder(folder, sizeof(folder)))
		return;
	memset(&hdr, 0, sizeof(hdr));
	memcpy(hdr.magic, LT2_GLOWS_O_MAGIC, 8);
	hdr.version = LT2_GLOWS_O_VERSION;
	hdr.endian = LT2_GLOWS_ENDIAN;
	hdr.entry_count = obj_glow_cache.count;
	hdr.bsp_key[0] = obj_glow_cache.bsp_key[0];
	hdr.bsp_key[1] = obj_glow_cache.bsp_key[1];
	lt2_bake_hash_start(hdr.payload_hash);
	for (i = 0; i < obj_glow_cache.count; i++)
	{
		const struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[i];
		struct lt2_glows_o_entry_disk ed;

		ed.app_key[0] = e->app_key[0];
		ed.app_key[1] = e->app_key[1];
		ed.tri_count = e->tri_count;
		ed.kind = e->kind;
		lt2_bake_hash(hdr.payload_hash, &ed, sizeof(ed));
		lt2_bake_hash(hdr.payload_hash, e->drawn, (size_t)e->tri_count * sizeof(e->drawn[0]));
		total_tris += e->tri_count;
	}
	hdr.total_tris = total_tris;
	snprintf(path, sizeof(path), "%s/glows_o_%016llx%016llx.bin", folder,
		(unsigned long long)hdr.bsp_key[0], (unsigned long long)hdr.bsp_key[1]);
	snprintf(tmp, sizeof(tmp), "%s.tmp.%lu.%u", path, lt2_bake_pid(), ++seq);
	file = fopen(tmp, "wb");
	if (!file)
		return;
	ok = fwrite(&hdr, sizeof(hdr), 1, file) == 1;
	for (i = 0; ok && i < obj_glow_cache.count; i++)
	{
		const struct lt2_obj_glow_cache_entry *e = &obj_glow_cache.entries[i];
		struct lt2_glows_o_entry_disk ed;
		size_t bytes = (size_t)e->tri_count * sizeof(e->drawn[0]);

		ed.app_key[0] = e->app_key[0];
		ed.app_key[1] = e->app_key[1];
		ed.tri_count = e->tri_count;
		ed.kind = e->kind;
		ok = fwrite(&ed, sizeof(ed), 1, file) == 1 && fwrite(e->drawn, 1, bytes, file) == bytes;
	}
	if (!fclose(file) && ok)
		(void)lt2_bake_atomic_rename(tmp, path);
	else
		remove(tmp);
}

static void lt2_bake_object_glows_finish(void)
{
	static uint32_t handles[LT2_BAKE_OBJECT_GLOW_OBJECTS];
	static float boxes[LT2_BAKE_OBJECT_GLOW_OBJECTS][2][3], power[LT2_BAKE_OBJECT_GLOW_OBJECTS][4];
	static float changed[LT2_BAKE_BOXES + 1][2][3];
	static int kinds_of[LT2_BAKE_OBJECT_GLOW_OBJECTS];
	int index, k, objects = 0, found = 0, a, b;

	/* (each object's light: its power, its middle, its reach) */
	for (index = 0; index < bake.object_glow_count; index++)
	{
		const float *one = object_glow_list[index];
		uint32_t handle, word, glows_at;
		float lit, middle[3];
		int axis;

		memcpy(&glows_at, one + 13, sizeof(glows_at));
		memcpy(&handle, one + 15, sizeof(handle));
		memcpy(&word, one + 14, sizeof(word));
		lit = lt2_bake_luminance(object_glow_drawn[index]) * xgpu_vulkan_lt2_material_glow_light(word & 0xFFFFu) *
			xgpu_vulkan_lt2_material_emission_scale(word & 0xFFFFu) * one[7] * ((word >> 31) ? 0.5f : 0.25f) /
			3.14159265f;
		if (!(lit > 0.0f) || !(object_glow_drawn[index][3] > 0.0f))
			continue;
		for (k = 0; k < objects && handles[k] != handle; k++)
			;
		if (k == objects)
		{
			if (objects == LT2_BAKE_OBJECT_GLOW_OBJECTS)
				continue;
			handles[objects] = handle;
			kinds_of[objects] = 0;
			memset(power[objects], 0, sizeof(power[objects]));
			for (axis = 0; axis < 3; axis++)
			{
				boxes[objects][0][axis] = 1.0e30f;
				boxes[objects][1][axis] = -1.0e30f;
			}
			objects++;
		}
		for (axis = 0; axis < 3; axis++)
		{
			middle[axis] = one[axis] + (one[4 + axis] + one[8 + axis]) / 3.0f;
			boxes[k][0][axis] = fminf(boxes[k][0][axis], middle[axis]);
			boxes[k][1][axis] = fmaxf(boxes[k][1][axis], middle[axis]);
		}
		power[k][0] += lit;
		/* (its colour: what it draws, weighted by its triangles' area, for the log) */
		for (axis = 0; axis < 3; axis++)
			power[k][1 + axis] += object_glow_drawn[index][axis] * one[7];
		kinds_of[k] |= 1 << (glows_at != 0xFFFFFFFFu ? 1 : 0);
	}
	for (k = 0; k < objects; k++)
	{
		float reach = sqrtf(power[k][0] / LT2_BAKE_OBJECT_GLOW_LEAST);
		int axis;

		for (axis = 0; axis < 3; axis++)
		{
			boxes[k][0][axis] -= reach;
			boxes[k][1][axis] += reach;
		}
	}
	/* (what came and went, by handle, against the last measure's:
	baked again in its boxes, once a bake is whole) */
	{
		int was_measured = bake.object_glows_measured;
		int significant_found = 0;

		for (a = 0; a < bake.object_glow_objects; a++)
		{
			for (b = 0; b < objects && handles[b] != object_glow_handles[a]; b++)
				;
			if (b == objects)
			{
				if (found <= LT2_BAKE_BOXES)
					memcpy(changed[found], object_glow_boxes[a], sizeof(changed[0]));
				if (object_glow_powers[a] >= 0.05f)
					significant_found++;
				found++;
			}
		}
		for (b = 0; b < objects; b++)
		{
			for (a = 0; a < bake.object_glow_objects && object_glow_handles[a] != handles[b]; a++)
				;
			if (a == bake.object_glow_objects)
			{
				if (found <= LT2_BAKE_BOXES)
					memcpy(changed[found], boxes[b], sizeof(changed[0]));
				if (power[b][0] >= 0.05f)
					significant_found++;
				found++;
			}
		}
		if (found && bake.state == LT2_BAKE_WHOLE)
			xgpu_vulkan_lt2_bake_changed((const float (*)[2][3])changed, found <= LT2_BAKE_BOXES ? found :
				LT2_BAKE_BOXES + 1);
		memcpy(object_glow_handles, handles, sizeof(handles[0]) * (size_t)objects);
		memcpy(object_glow_boxes, boxes, sizeof(boxes[0]) * (size_t)objects);
		for (k = 0; k < objects; k++)
			object_glow_powers[k] = power[k][0];
		bake.object_glow_objects = objects;
		bake.object_glows_measured = 1;
		xgpu_vulkan_rt_store_object_glows_baked(bake.remaster ? handles : NULL, bake.remaster ? objects : 0);
		if (!bake.sources_only || !was_measured || significant_found > 0)
		{
			float strongest = 0.0f;

			for (k = 0; k < objects; k++)
				strongest = fmaxf(strongest, power[k][0]);
			/* (each lit object, the first dozen: its power, colour, kind and place) */
			for (k = 0; k < objects && k < 12; k++)
			{
				float sum = power[k][1] + power[k][2] + power[k][3];

				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: a still object's glow: object %08x, %s, its power %.3g, "
					"its colour %.3f %.3f %.3f (a share of the sum), at %.1f %.1f %.1f", handles[k],
					kinds_of[k] == 3 ? "its model and additive parts" : kinds_of[k] == 2 ? "its additive parts" :
					"its model", (double)power[k][0], sum > 0.0f ? (double)(power[k][1] / sum) : 0.0,
					sum > 0.0f ? (double)(power[k][2] / sum) : 0.0, sum > 0.0f ? (double)(power[k][3] / sum) : 0.0,
					(double)(boxes[k][0][0] + boxes[k][1][0]) * 0.5, (double)(boxes[k][0][1] + boxes[k][1][1]) * 0.5,
					(double)(boxes[k][0][2] + boxes[k][1][2]) * 0.5);
			}
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still objects' glows: %d objects lit (%d triangles), "
				"the strongest's power %.3g (its reach %.1f); %d came or went", objects, bake.object_glow_count,
				(double)strongest, sqrt((double)strongest / LT2_BAKE_OBJECT_GLOW_LEAST), found);
			/* (the lamps made again with them, at the next look) */
			bake.inputs = 0;
		}
	}
}

static void lt2_bake_object_glows(struct xgpu_vulkan_lt2_frame *frame)
{
	uint64_t now[2];
	int index, k, count[2] = { 0, 0 }, found = 0;

	if (!bake.made || bake.state == LT2_BAKE_NONE || lt2_bake_glow_busy(bake.object_glow_serial))
		return;
	bake.object_glow_serial = 0;
	if (bake.object_glows_made != bake.made)
	{
		lt2_obj_glow_pending_clear();
		bake.object_glows_made = bake.made;
		bake.object_glows_measured = 0;
		bake.object_glow_readback = 0;
		bake.object_glow_count = 0;
		bake.object_glow_objects = 0;
		bake.object_glows_hash[0] = bake.object_glows_hash[1] = 0;
		xgpu_vulkan_rt_store_object_glows_baked(NULL, 0);
	}
	/* (a measure under way: read once the GPU is done with it) */
	if (bake.object_glow_readback)
	{
		const uint32_t *read[2];
		uint32_t u, g, j;
		int cache_dirty = 0;

		bake.object_glow_readback = 0;
		for (k = 0; k < 2; k++)
			read[k] = bake.object_glow_buffers[k] ? (const uint32_t *)xgpu_vulkan_buffer_contents(
				bake.object_glow_buffers[k]) : NULL;
		for (u = 0; u < obj_glow_pending.unique_count; u++)
		{
			const struct lt2_obj_glow_unique *un = &obj_glow_pending.uniques[u];
			const uint32_t *words;
			uint32_t n;
			float (*measured)[4];

			if (un->job_first == 0xFFFFFFFFu)
				continue;
			words = read[un->kind];
			n = words ? words[0] : 0u;
			measured = calloc(un->tri_count, sizeof(*measured));
			if (!measured)
				continue;
			for (j = 0; j < un->tri_count; j++)
			{
				uint32_t at = un->job_first + j;

				if (words && at < n)
					memcpy(measured[j], &words[1u + n * 4u + at * 4u], sizeof(measured[j]));
				if (!isfinite(measured[j][0]) || !isfinite(measured[j][1]) ||
					!isfinite(measured[j][2]) || !isfinite(measured[j][3]))
					memset(measured[j], 0, sizeof(measured[j]));
			}
			for (g = 0; g < obj_glow_pending.group_count; g++)
			{
				const struct lt2_obj_glow_group *gr = &obj_glow_pending.groups[g];

				if (gr->unique_index != u)
					continue;
				for (j = 0; j < gr->tri_count; j++)
					memcpy(object_glow_drawn[obj_glow_pending.group_indices[gr->tri_offset + j]],
						measured[j], sizeof(measured[j]));
			}
			if (un->cacheable)
			{
				lt2_obj_glow_cache_upsert(un->app_key, un->kind, un->tri_count,
					(const float (*)[4])measured);
				cache_dirty = 1;
			}
			free(measured);
		}
		lt2_obj_glow_pending_clear();
		if (cache_dirty)
			lt2_obj_glow_cache_save();
		lt2_bake_object_glows_finish();
		return;
	}
	/* (the list as it would be now: listed and measured again where it differs) */
	found = xgpu_vulkan_rt_store_object_glows(NULL, 0, now);
	if (found < 0 || (!memcmp(now, bake.object_glows_hash, sizeof(now)) && bake.object_glows_measured))
		return;
	if (!found)
	{
		bake.object_glow_count = 0;
		memcpy(bake.object_glows_hash, now, sizeof(now));
		if (bake.object_glow_objects > 0)
			lt2_bake_object_glows_finish();
		else
			bake.object_glows_measured = 1;
		return;
	}
	/* (room for them all: the list, its measures and its jobs' buffers
	grown to the count, no glow left out) */
	if (found > object_glow_room)
	{
		float (*list)[16] = realloc(object_glow_list, sizeof(*list) * (size_t)found);
		float (*drawn)[4] = list ? realloc(object_glow_drawn, sizeof(*drawn) * (size_t)found) : NULL;

		if (list)
			object_glow_list = list;
		if (drawn)
			object_glow_drawn = drawn;
		if (!drawn)
		{
			bake.object_glow_count = 0;
			bake.object_glows_measured = 1;
			return;
		}
		object_glow_room = found;
		for (k = 0; k < 2; k++)
		{
			xgpu_vulkan_lt2_buffer_free(bake.object_glow_buffers[k]);
			bake.object_glow_buffers[k] = xgpu_vulkan_buffer_create((1u + (uint32_t)found * 8u) *
				(uint32_t)sizeof(uint32_t));
		}
	}
	bake.object_glow_count = xgpu_vulkan_rt_store_object_glows(object_glow_list, object_glow_room, now);
	if (bake.object_glow_count > object_glow_room)
		bake.object_glow_count = object_glow_room;
	/* (resolve each one's maps on demand before computing cache keys or measuring:
	a map not yet looked for reads as nothing; wait up to wait_limit) */
	{
		float wait_limit = lt2_bake_wait_limit(LT2_BAKE_DIFFER_SECONDS);
		uint32_t last_mat = 0xFFFFFFFFu, last_at = 0xFFFFFFFFu, last_cnt = 0u;

		for (index = 0; index < bake.object_glow_count; index++)
		{
			const float *one = object_glow_list[index];
			uint32_t glows_at, word, mat, gcnt;
			int ok;

			memcpy(&glows_at, one + 13, sizeof(glows_at));
			memcpy(&word, one + 14, sizeof(word));
			mat = word & 0xFFFFu;
			gcnt = (word >> 16) & 0x7FFFu;
			if (glows_at != 0xFFFFFFFFu)
			{
				if (glows_at == last_at && gcnt == last_cnt)
					continue;
				last_at = glows_at;
				last_cnt = gcnt;
				if (!xgpu_vulkan_rt_store_glow_maps_found(glows_at, gcnt))
					xgpu_vulkan_rt_textures_find_glows(glows_at, gcnt);
				ok = xgpu_vulkan_rt_store_glow_maps_found(glows_at, gcnt);
			}
			else
			{
				if (mat == last_mat)
					continue;
				last_mat = mat;
				if (!xgpu_vulkan_rt_store_material_maps_found(mat))
					xgpu_vulkan_rt_textures_find_material(mat);
				ok = xgpu_vulkan_rt_store_material_maps_found(mat);
			}
			if (!ok && bake.waited < wait_limit)
			{
				static uint64_t said;

				if (said != bake.made)
					host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still objects' glows wait for their maps (the first: "
						"%s, material %u, %.2f s in)", glows_at != 0xFFFFFFFFu ? "an additive part's" : "a model's",
						mat, (double)bake.waited);
				said = bake.made;
				memset(bake.object_glows_hash, 0, sizeof(bake.object_glows_hash));
				bake.object_glow_count = 0;
				return;
			}
		}
	}
	/* Group triangles by (instance, material), compute canonical appearance keys
	invariant to handles/mesh IDs/transforms, and deduplicate against the disk cache. */
	{
		uint64_t shader_hash[2];
		struct lt2_obj_glow_group *groups = NULL;
		struct lt2_obj_glow_unique *uniques = NULL;
		int *group_indices = malloc(sizeof(int) * (size_t)bake.object_glow_count);
		uint32_t group_count = 0, group_cap = 0, unique_count = 0, unique_cap = 0;
		uint32_t indices_used = 0, missing_uniques = 0, u, g, j;
		int run_start = 0;

		if (!group_indices)
		{
			bake.object_glow_count = 0;
			bake.object_glows_measured = 1;
			return;
		}
		lt2_bake_hash_start(shader_hash);
		lt2_bake_glow_code(shader_hash, 1);
		while (run_start < bake.object_glow_count)
		{
			uint32_t r_mesh, r_built, r_glows_at, r_word, r_gcnt;
			int run_end = run_start + 1;
			uint32_t run_mats_stack[16], *run_mats = run_mats_stack;
			uint32_t run_mat_count = 0, run_mat_cap = 16;

			memcpy(&r_mesh, object_glow_list[run_start] + 3, sizeof(uint32_t));
			memcpy(&r_built, object_glow_list[run_start] + 12, sizeof(uint32_t));
			memcpy(&r_glows_at, object_glow_list[run_start] + 13, sizeof(uint32_t));
			memcpy(&r_word, object_glow_list[run_start] + 14, sizeof(uint32_t));
			r_gcnt = (r_word >> 16) & 0x7FFFu;
			while (run_end < bake.object_glow_count)
			{
				uint32_t m2, b2, g2;

				memcpy(&m2, object_glow_list[run_end] + 3, sizeof(uint32_t));
				memcpy(&b2, object_glow_list[run_end] + 12, sizeof(uint32_t));
				memcpy(&g2, object_glow_list[run_end] + 13, sizeof(uint32_t));
				if (m2 != r_mesh || b2 != r_built || g2 != r_glows_at)
					break;
				run_end++;
			}
			for (index = run_start; index < run_end; index++)
			{
				uint32_t w, mat, m_i;

				memcpy(&w, object_glow_list[index] + 14, sizeof(w));
				mat = w & 0xFFFFu;
				for (m_i = 0; m_i < run_mat_count && run_mats[m_i] != mat; m_i++)
					;
				if (m_i == run_mat_count)
				{
					if (run_mat_count == run_mat_cap)
					{
						uint32_t new_cap = run_mat_cap * 2u;
						uint32_t *grown = run_mats == run_mats_stack ?
							malloc(sizeof(uint32_t) * new_cap) :
							realloc(run_mats, sizeof(uint32_t) * new_cap);

						if (!grown)
							break;
						if (run_mats == run_mats_stack)
							memcpy(grown, run_mats_stack, sizeof(run_mats_stack));
						run_mats = grown;
						run_mat_cap = new_cap;
					}
					run_mats[run_mat_count++] = mat;
				}
			}
			for (j = 0; j < run_mat_count; j++)
			{
				uint32_t mat = run_mats[j], tri_offset = indices_used, tri_count = 0;
				struct lt2_obj_glow_group grp;

				memset(&grp, 0, sizeof(grp));
				grp.kind = r_glows_at != 0xFFFFFFFFu ? 1u : 0u;
				grp.tri_offset = tri_offset;
				for (index = run_start; index < run_end; index++)
				{
					uint32_t w;

					memcpy(&w, object_glow_list[index] + 14, sizeof(w));
					if ((w & 0xFFFFu) != mat)
						continue;
					group_indices[indices_used++] = index;
					tri_count++;
				}
				grp.tri_count = tri_count;
				grp.cacheable = xgpu_vulkan_rt_store_object_glow_key(r_mesh, mat, r_built, r_glows_at, r_gcnt,
					shader_hash, xgpu_vulkan_rt_texture_slot_hash, grp.app_key);
				if (grp.cacheable)
				{
					uint32_t ti;

					lt2_bake_hash(grp.app_key, &tri_count, sizeof(tri_count));
					for (ti = 0; ti < tri_count; ti++)
					{
						uint32_t tri_id;

						memcpy(&tri_id, object_glow_list[group_indices[tri_offset + ti]] + 11, sizeof(tri_id));
						lt2_bake_hash(grp.app_key, &tri_id, sizeof(tri_id));
					}
				}
				if (group_count >= group_cap)
				{
					uint32_t cap = group_cap ? group_cap * 2u : 64u;
					struct lt2_obj_glow_group *grown = realloc(groups, sizeof(*grown) * cap);

					if (!grown)
					{
						if (run_mats != run_mats_stack)
							free(run_mats);
						free(groups);
						free(uniques);
						free(group_indices);
						return;
					}
					groups = grown;
					group_cap = cap;
				}
				u = unique_count;
				if (grp.cacheable)
				{
					for (u = 0; u < unique_count; u++)
						if (uniques[u].cacheable &&
							uniques[u].app_key[0] == grp.app_key[0] &&
							uniques[u].app_key[1] == grp.app_key[1] &&
							uniques[u].kind == grp.kind &&
							uniques[u].tri_count == grp.tri_count)
							break;
				}
				if (u == unique_count)
				{
					if (unique_count >= unique_cap)
					{
						uint32_t cap = unique_cap ? unique_cap * 2u : 32u;
						struct lt2_obj_glow_unique *grown = realloc(uniques, sizeof(*grown) * cap);

						if (!grown)
						{
							if (run_mats != run_mats_stack)
								free(run_mats);
							free(groups);
							free(uniques);
							free(group_indices);
							return;
						}
						uniques = grown;
						unique_cap = cap;
					}
					uniques[unique_count].app_key[0] = grp.app_key[0];
					uniques[unique_count].app_key[1] = grp.app_key[1];
					uniques[unique_count].kind = grp.kind;
					uniques[unique_count].tri_count = grp.tri_count;
					uniques[unique_count].rep_group = group_count;
					uniques[unique_count].job_first = 0xFFFFFFFFu;
					uniques[unique_count].cacheable = grp.cacheable;
					uniques[unique_count].cache_index = -1;
					unique_count++;
				}
				grp.unique_index = u;
				groups[group_count++] = grp;
			}
			if (run_mats != run_mats_stack)
				free(run_mats);
			run_start = run_end;
		}
		lt2_obj_glow_cache_load();
		for (u = 0; u < unique_count; u++)
		{
			if (uniques[u].cacheable)
				uniques[u].cache_index = lt2_obj_glow_cache_find(uniques[u].app_key, uniques[u].kind,
					uniques[u].tri_count);
			if (uniques[u].cache_index < 0)
				missing_uniques++;
		}
		/* Scatter every cached appearance into object_glow_drawn[] */
		for (g = 0; g < group_count; g++)
		{
			int ci = uniques[groups[g].unique_index].cache_index;

			if (ci < 0)
				continue;
			for (j = 0; j < groups[g].tri_count; j++)
				memcpy(object_glow_drawn[group_indices[groups[g].tri_offset + j]],
					obj_glow_cache.entries[ci].drawn[j], sizeof(object_glow_drawn[0]));
		}
		if (!missing_uniques)
		{
			free(groups);
			free(uniques);
			free(group_indices);
			memcpy(bake.object_glows_hash, now, sizeof(now));
			host_logf(HOST_LOG_INFO,
				"vulkan: lt2 bake: loaded %u still-object glow triangles (%u appearances) from disk cache",
				(unsigned)bake.object_glow_count, (unsigned)unique_count);
			lt2_bake_object_glows_finish();
			return;
		}
		/* Partial or full miss: dispatch ONLY the missing unique appearances to GPU */
		memcpy(bake.object_glows_hash, now, sizeof(now));
		if (!bake.object_glow_buffers[0] || !bake.object_glow_buffers[1])
		{
			free(groups);
			free(uniques);
			free(group_indices);
			bake.object_glow_count = 0;
			bake.object_glows_measured = 1;
			return;
		}
		{
			uint32_t *words[2];

			for (k = 0; k < 2; k++)
				words[k] = (uint32_t *)xgpu_vulkan_buffer_contents(bake.object_glow_buffers[k]);
			if (!words[0] || !words[1])
			{
				free(groups);
				free(uniques);
				free(group_indices);
				bake.object_glow_count = 0;
				bake.object_glows_measured = 1;
				return;
			}
			for (u = 0; u < unique_count; u++)
			{
				const struct lt2_obj_glow_group *rep;

				if (uniques[u].cache_index >= 0)
					continue;
				rep = &groups[uniques[u].rep_group];
				uniques[u].job_first = (uint32_t)count[uniques[u].kind];
				for (j = 0; j < rep->tri_count; j++)
				{
					const float *one = object_glow_list[group_indices[rep->tri_offset + j]];
					uint32_t job[4], glows_at, word;
					uint32_t kind = uniques[u].kind;

					memcpy(&job[0], one + 3, sizeof(uint32_t));
					memcpy(&job[1], one + 11, sizeof(uint32_t));
					memcpy(&glows_at, one + 13, sizeof(uint32_t));
					memcpy(&word, one + 14, sizeof(uint32_t));
					if (kind)
					{
						job[2] = glows_at;
						job[3] = (word >> 16) & 0x7FFFu;
					}
					else
					{
						memcpy(&job[2], one + 12, sizeof(uint32_t));
						job[3] = word & 0xFFFFu;
					}
					memcpy(&words[kind][1u + (uint32_t)count[kind] * 4u], job, sizeof(job));
					count[kind]++;
				}
			}
			for (k = 0; k < 2; k++)
				words[k][0] = (uint32_t)count[k];
		}
		for (k = 0; k < 2; k++)
		{
			if (!count[k])
				continue;
			if (!lt2_bake_glow_run(frame, k ? "lt2_bake_glow_draw.comp" : "lt2_bake_object_glow.comp",
				(uint32_t)count[k], bake.object_glow_buffers[k], &bake.object_glow_serial))
			{
				free(groups);
				free(uniques);
				free(group_indices);
				bake.object_glows_hash[0] = bake.object_glows_hash[1] = 0;
				xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
				return;
			}
		}
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
		lt2_obj_glow_pending_clear();
		obj_glow_pending.groups = groups;
		obj_glow_pending.group_count = group_count;
		obj_glow_pending.group_indices = group_indices;
		obj_glow_pending.uniques = uniques;
		obj_glow_pending.unique_count = unique_count;
		bake.object_glow_readback = 1;
	}
}

/* Match emissive lamp lens materials that emit real volumetric spotlight cones
 * (b40_foglight, b40_spotlight, b30 area lights) and return cone parameters. */
static int lt2_bake_volume_spot_material(uint32_t material, float *outer_cos, float *inner_cos,
	float *range, float *density)
{
	const char *name = xgpu_vulkan_lt2_material_name(material);

	if (!name || !*name)
		return 0;
	if (strstr(name, "b40_foglampsource"))
	{
		*outer_cos = 0.875f; /* ~29 deg half-angle */
		*inner_cos = 0.975f; /* ~13 deg */
		*range = 18.0f;
		*density = 4.50f;
		return 1;
	}
	if (strstr(name, "b40_smalllightsource"))
	{
		*outer_cos = 0.895f; /* ~26 deg half-angle */
		*inner_cos = 0.980f; /* ~11 deg */
		*range = 15.0f;
		*density = 3.50f;
		return 1;
	}
	if (strstr(name, "b40_flashlight") || strstr(name, "b40_foglamp_50a"))
	{
		*outer_cos = 0.870f;
		*inner_cos = 0.970f;
		*range = 16.0f;
		*density = 2.80f;
		return 1;
	}
	if (strstr(name, "light fixtures/shaders/area lights"))
	{
		*outer_cos = 0.820f; /* ~35 deg half-angle */
		*inner_cos = 0.955f;
		*range = 14.0f;
		*density = 2.20f;
		return 1;
	}
	return 0;
}

static void lt2_bake_volume_spot_accum(struct xgpu_vulkan_lt2_volume_spot *spots, float *weights, int *count,
	const float c0[3], const float e1[3], const float e2[3], const float radiance[3],
	float outer_cos, float inner_cos, float range, float density)
{
	float cr[3], len, area, nx, ny, nz, cx, cy, cz, flux, lum;
	int i, k;

	cr[0] = e1[1] * e2[2] - e1[2] * e2[1];
	cr[1] = e1[2] * e2[0] - e1[0] * e2[2];
	cr[2] = e1[0] * e2[1] - e1[1] * e2[0];
	len = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
	if (!(len > 1.0e-7f))
		return;
	area = 0.5f * len;
	nx = cr[0] / len;
	ny = cr[1] / len;
	nz = cr[2] / len;
	lum = 0.2126f * radiance[0] + 0.7152f * radiance[1] + 0.0722f * radiance[2];
	flux = lum * area;
	if (!(flux > 1.0e-4f))
		return;
	cx = c0[0] + (e1[0] + e2[0]) * (1.0f / 3.0f);
	cy = c0[1] + (e1[1] + e2[1]) * (1.0f / 3.0f);
	cz = c0[2] + (e1[2] + e2[2]) * (1.0f / 3.0f);

	for (i = 0; i < *count; i++)
	{
		float w = weights[i];
		float px = spots[i].pos[0] / w, py = spots[i].pos[1] / w, pz = spots[i].pos[2] / w;
		float dx = cx - px, dy = cy - py, dz = cz - pz;
		float ax = spots[i].axis[0], ay = spots[i].axis[1], az = spots[i].axis[2];
		float alen = sqrtf(ax * ax + ay * ay + az * az);
		if (dx * dx + dy * dy + dz * dz < 2.25f && alen > 1.0e-6f &&
			(ax * nx + ay * ny + az * nz) / alen > 0.65f)
		{
			spots[i].pos[0] += cx * flux;
			spots[i].pos[1] += cy * flux;
			spots[i].pos[2] += cz * flux;
			spots[i].axis[0] += nx * area;
			spots[i].axis[1] += ny * area;
			spots[i].axis[2] += nz * area;
			for (k = 0; k < 3; k++)
				spots[i].color[k] += radiance[k] * area;
			weights[i] += flux;
			return;
		}
	}
	if (*count >= 256)
		return;
	i = (*count)++;
	memset(&spots[i], 0, sizeof(spots[i]));
	spots[i].pos[0] = cx * flux;
	spots[i].pos[1] = cy * flux;
	spots[i].pos[2] = cz * flux;
	spots[i].range = range;
	for (k = 0; k < 3; k++)
		spots[i].color[k] = radiance[k] * area;
	spots[i].outer_cos = outer_cos;
	spots[i].axis[0] = nx * area;
	spots[i].axis[1] = ny * area;
	spots[i].axis[2] = nz * area;
	spots[i].inner_cos = inner_cos;
	spots[i].radius = 0.25f;
	spots[i].density_scale = density;
	spots[i].t_near = 0.08f;
	spots[i].meta = 0xFFFFu;
	weights[i] = flux;
}

static void lt2_bake_volume_spots_build(void)
{
	float weights[256];
	int count = 0, i, k;
	int index;
	const struct xgpu_vulkan_lt2_light *still = NULL;
	int still_count;

	for (index = 0; bake.remaster && bake.glows_measured && index < bake.glow_count; index++)
	{
		uint32_t mat;
		float oc, ic, rg, dn;
		if (!glow_lit[index])
			continue;
		memcpy(&mat, &glow_list[index][11], sizeof(mat));
		if (lt2_bake_volume_spot_material(mat, &oc, &ic, &rg, &dn))
			lt2_bake_volume_spot_accum(bake.volume_spots, weights, &count,
				glow_list[index], glow_list[index] + 4, glow_list[index] + 8, glow_light[index],
				oc, ic, rg, dn);
	}
	for (index = 0; bake.remaster && bake.object_glows_measured && index < bake.object_glow_count; index++)
	{
		const float *one = object_glow_list[index];
		uint32_t word;
		float oc, ic, rg, dn, scale, rad[3];
		if (!(object_glow_drawn[index][3] > 0.0f))
			continue;
		memcpy(&word, one + 14, sizeof(word));
		if (!lt2_bake_volume_spot_material(word & 0xFFFFu, &oc, &ic, &rg, &dn))
			continue;
		scale = xgpu_vulkan_lt2_material_glow_light(word & 0xFFFFu) *
			xgpu_vulkan_lt2_material_emission_scale(word & 0xFFFFu);
		for (k = 0; k < 3; k++)
			rad[k] = object_glow_drawn[index][k] * scale;
		lt2_bake_volume_spot_accum(bake.volume_spots, weights, &count, one, one + 4, one + 8, rad,
			oc, ic, rg, dn);
	}
	for (i = 0; i < count; i++)
	{
		float w = weights[i];
		float ax = bake.volume_spots[i].axis[0], ay = bake.volume_spots[i].axis[1], az = bake.volume_spots[i].axis[2];
		float alen = sqrtf(ax * ax + ay * ay + az * az);
		float lum;
		if (!(w > 0.0f) || !(alen > 1.0e-6f))
			continue;
		ax /= alen; ay /= alen; az /= alen;
		bake.volume_spots[i].axis[0] = ax;
		bake.volume_spots[i].axis[1] = ay;
		bake.volume_spots[i].axis[2] = az;
		bake.volume_spots[i].pos[0] = bake.volume_spots[i].pos[0] / w + ax * 0.06f;
		bake.volume_spots[i].pos[1] = bake.volume_spots[i].pos[1] / w + ay * 0.06f;
		bake.volume_spots[i].pos[2] = bake.volume_spots[i].pos[2] / w + az * 0.06f;
		lum = 0.2126f * bake.volume_spots[i].color[0] + 0.7152f * bake.volume_spots[i].color[1] +
			0.0722f * bake.volume_spots[i].color[2];
		if (lum > 40.0f)
		{
			float s = 40.0f / lum;
			for (k = 0; k < 3; k++)
				bake.volume_spots[i].color[k] *= s;
		}
	}
	still_count = xgpu_vulkan_lt2_lights_still(&still);
	for (i = 0; i < still_count && count < 256; i++)
	{
		const struct xgpu_vulkan_lt2_light *l = &still[i];
		struct xgpu_vulkan_lt2_volume_spot *s;
		float lum;
		if ((int)(l->axis[3] + 0.5f) != LT2_LIGHT_SPOT || !(l->colour[3] > 0.05f))
			continue;
		lum = 0.2126f * l->colour[0] + 0.7152f * l->colour[1] + 0.0722f * l->colour[2];
		if (!(lum > 0.05f))
			continue;
		s = &bake.volume_spots[count++];
		memset(s, 0, sizeof(*s));
		for (k = 0; k < 3; k++)
		{
			s->pos[k] = l->position[k];
			s->color[k] = l->colour[k];
			s->axis[k] = l->axis[k];
		}
		s->range = l->position[3] > 0.0f ? (l->position[3] < 48.0f ? l->position[3] : 48.0f) : 24.0f;
		s->outer_cos = l->colour[3];
		s->inner_cos = l->extent[3] > s->outer_cos ? l->extent[3] : (s->outer_cos + (1.0f - s->outer_cos) * 0.5f);
		s->radius = l->extent[0] > 0.05f ? l->extent[0] : 0.12f;
		s->density_scale = 1.25f;
		s->t_near = 0.05f;
		s->meta = 0xFFFFu;
	}
	bake.volume_spot_count = count;
	if (count > 0)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 volume: %d static volumetric spotlight cones clustered", count);
}

int xgpu_vulkan_lt2_bake_volume_spots(const struct xgpu_vulkan_lt2_volume_spot **spots)
{
	if (spots)
		*spots = bake.volume_spot_count > 0 ? bake.volume_spots : NULL;
	return bake.present ? bake.volume_spot_count : 0;
}

/* the lamps' words made again from what they come from, their hash; then
each glow marked (word 11, after the hash: lt/lt2_bake_power.comp's, which
the bake does not read) */
struct lt2_merge_lamp
{
	float c0[3], e1[3], e2[3];
	float n[3];
	float rad[3];
	float area;
	float replaced;
	uint32_t kind_word;
	unsigned char alive;
};

struct lt2_merge_edge
{
	float a[3], b[3];
	float extra[3];
	uint32_t lamp;
	uint32_t next;
};

struct lt2_merge_cell
{
	int32_t x, y, z;
	uint32_t head;
};

static uint32_t lt2_merge_cell_hash(int32_t x, int32_t y, int32_t z)
{
	uint32_t h = (uint32_t)x * 73856093u ^ (uint32_t)y * 19349663u ^ (uint32_t)z * 83492791u;

	h ^= h >> 16;
	h *= 0x7feb352du;
	h ^= h >> 15;
	h *= 0x846ca68bu;
	h ^= h >> 16;
	return h;
}

static int lt2_merge_quantize_mid(const float a[3], const float b[3], int32_t out[3])
{
	const float inv_cell = 160.0f; /* 6.25e-3 wu cell > 5.0e-3 wu endpoint eps */
	int k;

	for (k = 0; k < 3; k++)
	{
		float m = 0.5f * (a[k] + b[k]);

		if (!isfinite(m) || fabsf(m) > 1.0e5f)
			return 0;
		out[k] = (int32_t)floorf(m * inv_cell);
	}
	return 1;
}

static float lt2_merge_dist2(const float a[3], const float b[3])
{
	float dx = a[0] - b[0], dy = a[1] - b[1], dz = a[2] - b[2];

	return dx * dx + dy * dy + dz * dz;
}

static void lt2_merge_table_insert(struct lt2_merge_cell *table, uint32_t mask, struct lt2_merge_edge *edges,
	uint32_t edge_index, int32_t cx, int32_t cy, int32_t cz)
{
	uint32_t slot = lt2_merge_cell_hash(cx, cy, cz) & mask;

	for (;;)
	{
		if (table[slot].head == 0xFFFFFFFFu)
		{
			table[slot].x = cx;
			table[slot].y = cy;
			table[slot].z = cz;
			table[slot].head = edge_index;
			edges[edge_index].next = 0xFFFFFFFFu;
			return;
		}
		if (table[slot].x == cx && table[slot].y == cy && table[slot].z == cz)
		{
			edges[edge_index].next = table[slot].head;
			table[slot].head = edge_index;
			return;
		}
		slot = (slot + 1u) & mask;
	}
}

static uint32_t lt2_merge_table_find(const struct lt2_merge_cell *table, uint32_t mask, int32_t cx, int32_t cy,
	int32_t cz)
{
	uint32_t slot = lt2_merge_cell_hash(cx, cy, cz) & mask;

	for (;;)
	{
		if (table[slot].head == 0xFFFFFFFFu)
			return 0xFFFFFFFFu;
		if (table[slot].x == cx && table[slot].y == cy && table[slot].z == cz)
			return table[slot].head;
		slot = (slot + 1u) & mask;
	}
}

static int lt2_merge_compatible(const struct lt2_merge_lamp *a, const struct lt2_merge_lamp *b, int has_replaced)
{
	float nd;
	int c;

	if (a->kind_word != b->kind_word)
		return 0;
	nd = a->n[0] * b->n[0] + a->n[1] * b->n[1] + a->n[2] * b->n[2];
	if (nd < 0.996f)
		return 0;
	for (c = 0; c < 3; c++)
	{
		float ra = fabsf(a->rad[c]), rb = fabsf(b->rad[c]);
		float ref = ra > rb ? ra : rb;

		if (ref < 1.0e-4f)
			ref = 1.0e-4f;
		/* Texture-sampled glow triangles on the same light panel often vary by 2-15%;
		area-weighted averaging preserves exact total emitted flux (sum of area * rad). */
		if (fabsf(a->rad[c] - b->rad[c]) > 0.15f * ref)
			return 0;
	}
	if (has_replaced && fabsf(a->replaced - b->replaced) > 0.10f)
		return 0;
	return 1;
}

static void lt2_bake_lamps_merge_range(uint32_t first, uint32_t *count_io, float *replaced_io)
{
	const float eps = 5.0e-3f;
	const float eps2 = eps * eps;
	const float max_edge2 = LT2_BAKE_QUAD_MAX_EDGE * LT2_BAKE_QUAD_MAX_EDGE;
	uint32_t count = count_io ? *count_io : 0u;
	uint32_t max_edges, cap, mask, i, out, edge_count;
	struct lt2_merge_lamp *items = NULL;
	struct lt2_merge_edge *edges = NULL;
	struct lt2_merge_cell *table = NULL;
	unsigned char *touched = NULL;
	int has_replaced = replaced_io != NULL;
	int round;

	if (!bake.read)
		lt2_bake_settings();
	if (!bake.quad_merge || count < 2u)
		return;
	max_edges = count * 4u;
	cap = 64u;
	while (cap < max_edges * 2u)
		cap <<= 1;
	mask = cap - 1u;
	items = calloc(count, sizeof(*items));
	edges = malloc(sizeof(*edges) * max_edges);
	table = malloc(sizeof(*table) * cap);
	touched = calloc(count, 1);
	if (!items || !edges || !table || !touched)
	{
		free(items);
		free(edges);
		free(table);
		free(touched);
		return;
	}
	for (i = 0; i < count; i++)
	{
		uint32_t at = LT2_BAKE_LAMPS_AT + (first + i) * 16u;
		float cr[3], len;
		int k;

		for (k = 0; k < 3; k++)
		{
			items[i].c0[k] = lt2_bake_get(at + (uint32_t)k);
			items[i].e1[k] = lt2_bake_get(at + 4u + (uint32_t)k);
			items[i].e2[k] = lt2_bake_get(at + 8u + (uint32_t)k);
			items[i].rad[k] = lt2_bake_get(at + 12u + (uint32_t)k);
		}
		items[i].kind_word = lamp_words[at + 3u];
		items[i].area = lt2_bake_get(at + 7u);
		items[i].replaced = has_replaced ? replaced_io[i] : 0.0f;
		items[i].alive = 1;
		cr[0] = items[i].e1[1] * items[i].e2[2] - items[i].e1[2] * items[i].e2[1];
		cr[1] = items[i].e1[2] * items[i].e2[0] - items[i].e1[0] * items[i].e2[2];
		cr[2] = items[i].e1[0] * items[i].e2[1] - items[i].e1[1] * items[i].e2[0];
		len = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
		if (len > 1.0e-12f && isfinite(len))
		{
			items[i].n[0] = cr[0] / len;
			items[i].n[1] = cr[1] / len;
			items[i].n[2] = cr[2] / len;
		}
	}

	/* Pass A: coplanar triangle pairs sharing an opposite diagonal -> parallelogram quads */
	memset(table, 0xFF, sizeof(*table) * cap);
	edge_count = 0;
	for (i = 0; i < count; i++)
	{
		uint32_t base_kind = items[i].kind_word & LT2_BAKE_LAMP_BASE_MASK;
		float v[3][3];
		int e, k;

		if ((items[i].kind_word & (LT2_BAKE_LAMP_QUAD | LT2_BAKE_LAMP_ANIMATED)) != 0u)
			continue;
		if (base_kind != LT2_BAKE_LAMP_TRIANGLE && base_kind != LT2_BAKE_LAMP_FIXTURE)
			continue;
		if (items[i].n[0] * items[i].n[0] + items[i].n[1] * items[i].n[1] + items[i].n[2] * items[i].n[2] < 0.5f)
			continue;
		for (k = 0; k < 3; k++)
		{
			v[0][k] = items[i].c0[k];
			v[1][k] = items[i].c0[k] + items[i].e1[k];
			v[2][k] = items[i].c0[k] + items[i].e2[k];
		}
		for (e = 0; e < 3; e++)
		{
			int32_t q[3];
			int ia = e, ib = (e + 1) % 3, iw = (e + 2) % 3;

			if (!lt2_merge_quantize_mid(v[ia], v[ib], q))
				continue;
			for (k = 0; k < 3; k++)
			{
				edges[edge_count].a[k] = v[ia][k];
				edges[edge_count].b[k] = v[ib][k];
				edges[edge_count].extra[k] = v[iw][k];
			}
			edges[edge_count].lamp = i;
			lt2_merge_table_insert(table, mask, edges, edge_count, q[0], q[1], q[2]);
			edge_count++;
		}
	}

	for (i = 0; i < count; i++)
	{
		uint32_t base_kind = items[i].kind_word & LT2_BAKE_LAMP_BASE_MASK;
		uint32_t best_j = 0xFFFFFFFFu;
		float best_ortho = 2.0f;
		float best_c0[3], best_e1[3], best_e2[3];
		float v[3][3];
		int e, k;

		if (!items[i].alive || touched[i] ||
			(items[i].kind_word & (LT2_BAKE_LAMP_QUAD | LT2_BAKE_LAMP_ANIMATED)) != 0u)
			continue;
		if (base_kind != LT2_BAKE_LAMP_TRIANGLE && base_kind != LT2_BAKE_LAMP_FIXTURE)
			continue;
		if (items[i].n[0] * items[i].n[0] + items[i].n[1] * items[i].n[1] + items[i].n[2] * items[i].n[2] < 0.5f)
			continue;
		for (k = 0; k < 3; k++)
		{
			v[0][k] = items[i].c0[k];
			v[1][k] = items[i].c0[k] + items[i].e1[k];
			v[2][k] = items[i].c0[k] + items[i].e2[k];
		}
		for (e = 0; e < 3; e++)
		{
			const float *u = v[e], *vp = v[(e + 1) % 3], *w1 = v[(e + 2) % 3];
			int32_t q[3];
			int dx, dy, dz;

			if (!lt2_merge_quantize_mid(u, vp, q))
				continue;
			for (dx = -1; dx <= 1; dx++)
				for (dy = -1; dy <= 1; dy++)
					for (dz = -1; dz <= 1; dz++)
					{
						uint32_t ei = lt2_merge_table_find(table, mask, q[0] + dx, q[1] + dy, q[2] + dz);

						for (; ei != 0xFFFFFFFFu; ei = edges[ei].next)
						{
							uint32_t j = edges[ei].lamp;
							float diag_len, tol, err[3], qe1[3], qe2[3], l1_2, l2_2, ortho;

							if (j == i || !items[j].alive || touched[j])
								continue;
							if ((items[j].kind_word & LT2_BAKE_LAMP_QUAD) != 0u)
								continue;
							if (!lt2_merge_compatible(&items[i], &items[j], has_replaced))
								continue;
							if (lt2_merge_dist2(u, edges[ei].b) > eps2 || lt2_merge_dist2(vp, edges[ei].a) > eps2)
								continue;
							diag_len = sqrtf(lt2_merge_dist2(u, vp));
							tol = 0.025f * diag_len;
							if (tol < 2.0e-3f)
								tol = 2.0e-3f;
							for (k = 0; k < 3; k++)
								err[k] = (w1[k] + edges[ei].extra[k]) - (u[k] + vp[k]);
							if (err[0] * err[0] + err[1] * err[1] + err[2] * err[2] > tol * tol)
								continue;
							for (k = 0; k < 3; k++)
							{
								qe1[k] = u[k] - w1[k];
								qe2[k] = vp[k] - w1[k];
							}
							l1_2 = qe1[0] * qe1[0] + qe1[1] * qe1[1] + qe1[2] * qe1[2];
							l2_2 = qe2[0] * qe2[0] + qe2[1] * qe2[1] + qe2[2] * qe2[2];
							if (!(l1_2 > 1.0e-10f) || !(l2_2 > 1.0e-10f))
								continue;
							ortho = fabsf(qe1[0] * qe2[0] + qe1[1] * qe2[1] + qe1[2] * qe2[2]) / sqrtf(l1_2 * l2_2);
							if (ortho < best_ortho)
							{
								best_ortho = ortho;
								best_j = j;
								for (k = 0; k < 3; k++)
								{
									best_c0[k] = w1[k];
									best_e1[k] = qe1[k];
									best_e2[k] = qe2[k];
								}
							}
						}
					}
		}
		if (best_j != 0xFFFFFFFFu)
		{
			float cr[3], new_area, w_sum;

			cr[0] = best_e1[1] * best_e2[2] - best_e1[2] * best_e2[1];
			cr[1] = best_e1[2] * best_e2[0] - best_e1[0] * best_e2[2];
			cr[2] = best_e1[0] * best_e2[1] - best_e1[1] * best_e2[0];
			if (cr[0] * items[i].n[0] + cr[1] * items[i].n[1] + cr[2] * items[i].n[2] < 0.0f)
			{
				for (k = 0; k < 3; k++)
				{
					float tmp = best_e1[k];

					best_e1[k] = best_e2[k];
					best_e2[k] = tmp;
					cr[k] = -cr[k];
				}
			}
			new_area = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
			if (new_area > 1.0e-12f && isfinite(new_area))
			{
				w_sum = items[i].area + items[best_j].area;
				if (w_sum > 0.0f)
				{
					for (k = 0; k < 3; k++)
						items[i].rad[k] = (items[i].rad[k] * items[i].area + items[best_j].rad[k] * items[best_j].area) / w_sum;
					items[i].replaced = (items[i].replaced * items[i].area + items[best_j].replaced * items[best_j].area) / w_sum;
				}
				for (k = 0; k < 3; k++)
				{
					items[i].c0[k] = best_c0[k];
					items[i].e1[k] = best_e1[k];
					items[i].e2[k] = best_e2[k];
					items[i].n[k] = cr[k] / new_area;
				}
				items[i].area = new_area;
				items[i].kind_word |= LT2_BAKE_LAMP_QUAD;
				items[best_j].alive = 0;
				touched[i] = 1;
				touched[best_j] = 1;
			}
		}
	}

	/* Pass B: collinear-edge quad-strip chaining (capped at LT2_BAKE_QUAD_MAX_EDGE) */
	for (round = 0; round < 6; round++)
	{
		uint32_t round_merges = 0;

		memset(touched, 0, count);
		memset(table, 0xFF, sizeof(*table) * cap);
		edge_count = 0;
		for (i = 0; i < count; i++)
		{
			float p[4][3], into[4][3];
			int s, k;

			if (!items[i].alive || (items[i].kind_word & LT2_BAKE_LAMP_QUAD) == 0u)
				continue;
			for (k = 0; k < 3; k++)
			{
				p[0][k] = items[i].c0[k];
				p[1][k] = items[i].c0[k] + items[i].e1[k];
				p[2][k] = items[i].c0[k] + items[i].e1[k] + items[i].e2[k];
				p[3][k] = items[i].c0[k] + items[i].e2[k];
				into[0][k] = items[i].e2[k];
				into[1][k] = -items[i].e1[k];
				into[2][k] = -items[i].e2[k];
				into[3][k] = items[i].e1[k];
			}
			for (s = 0; s < 4; s++)
			{
				int32_t q[3];
				int sb = (s + 1) & 3;

				if (!lt2_merge_quantize_mid(p[s], p[sb], q))
					continue;
				for (k = 0; k < 3; k++)
				{
					edges[edge_count].a[k] = p[s][k];
					edges[edge_count].b[k] = p[sb][k];
					edges[edge_count].extra[k] = into[s][k];
				}
				edges[edge_count].lamp = i;
				lt2_merge_table_insert(table, mask, edges, edge_count, q[0], q[1], q[2]);
				edge_count++;
			}
		}
		if (!edge_count)
			break;
		for (i = 0; i < count; i++)
		{
			float p[4][3], into[4][3];
			int s, k, merged = 0;

			if (!items[i].alive || touched[i] || (items[i].kind_word & LT2_BAKE_LAMP_QUAD) == 0u)
				continue;
			for (k = 0; k < 3; k++)
			{
				p[0][k] = items[i].c0[k];
				p[1][k] = items[i].c0[k] + items[i].e1[k];
				p[2][k] = items[i].c0[k] + items[i].e1[k] + items[i].e2[k];
				p[3][k] = items[i].c0[k] + items[i].e2[k];
				into[0][k] = items[i].e2[k];
				into[1][k] = -items[i].e1[k];
				into[2][k] = -items[i].e2[k];
				into[3][k] = items[i].e1[k];
			}
			for (s = 0; s < 4 && !merged; s++)
			{
				const float *a1 = p[s], *b1 = p[(s + 1) & 3], *into1 = into[s];
				float len1 = sqrtf(into1[0] * into1[0] + into1[1] * into1[1] + into1[2] * into1[2]);
				int32_t q[3];
				int dx, dy, dz;

				if (!(len1 > 1.0e-6f) || !lt2_merge_quantize_mid(a1, b1, q))
					continue;
				for (dx = -1; dx <= 1 && !merged; dx++)
					for (dy = -1; dy <= 1 && !merged; dy++)
						for (dz = -1; dz <= 1 && !merged; dz++)
						{
							uint32_t ei = lt2_merge_table_find(table, mask, q[0] + dx, q[1] + dy, q[2] + dz);

							for (; ei != 0xFFFFFFFFu && !merged; ei = edges[ei].next)
							{
								uint32_t j = edges[ei].lamp;
								const float *into2 = edges[ei].extra;
								float len2, cos_in, nc0[3], ne1[3], ne2[3], l1_2, l2_2, cr[3], new_area, w_sum;

								if (j == i || !items[j].alive || touched[j])
									continue;
								if (!lt2_merge_compatible(&items[i], &items[j], has_replaced))
									continue;
								if (lt2_merge_dist2(a1, edges[ei].b) > eps2 || lt2_merge_dist2(b1, edges[ei].a) > eps2)
									continue;
								len2 = sqrtf(into2[0] * into2[0] + into2[1] * into2[1] + into2[2] * into2[2]);
								if (!(len2 > 1.0e-6f))
									continue;
								cos_in = (into1[0] * into2[0] + into1[1] * into2[1] + into1[2] * into2[2]) / (len1 * len2);
								if (cos_in > -0.995f)
									continue;
								for (k = 0; k < 3; k++)
								{
									nc0[k] = a1[k] + into1[k];
									ne1[k] = into2[k] - into1[k];
									ne2[k] = b1[k] - a1[k];
								}
								l1_2 = ne1[0] * ne1[0] + ne1[1] * ne1[1] + ne1[2] * ne1[2];
								l2_2 = ne2[0] * ne2[0] + ne2[1] * ne2[1] + ne2[2] * ne2[2];
								if (l1_2 > max_edge2 || l2_2 > max_edge2)
									continue;
								cr[0] = ne1[1] * ne2[2] - ne1[2] * ne2[1];
								cr[1] = ne1[2] * ne2[0] - ne1[0] * ne2[2];
								cr[2] = ne1[0] * ne2[1] - ne1[1] * ne2[0];
								if (cr[0] * items[i].n[0] + cr[1] * items[i].n[1] + cr[2] * items[i].n[2] < 0.0f)
								{
									for (k = 0; k < 3; k++)
									{
										float tmp = ne1[k];

										ne1[k] = ne2[k];
										ne2[k] = tmp;
										cr[k] = -cr[k];
									}
								}
								new_area = sqrtf(cr[0] * cr[0] + cr[1] * cr[1] + cr[2] * cr[2]);
								if (!(new_area > 1.0e-12f) || !isfinite(new_area))
									continue;
								w_sum = items[i].area + items[j].area;
								if (w_sum > 0.0f)
								{
									for (k = 0; k < 3; k++)
										items[i].rad[k] = (items[i].rad[k] * items[i].area + items[j].rad[k] * items[j].area) / w_sum;
									items[i].replaced = (items[i].replaced * items[i].area + items[j].replaced * items[j].area) / w_sum;
								}
								for (k = 0; k < 3; k++)
								{
									items[i].c0[k] = nc0[k];
									items[i].e1[k] = ne1[k];
									items[i].e2[k] = ne2[k];
									items[i].n[k] = cr[k] / new_area;
								}
								items[i].area = new_area;
								items[j].alive = 0;
								touched[i] = 1;
								touched[j] = 1;
								round_merges++;
								merged = 1;
							}
						}
			}
		}
		if (!round_merges)
			break;
	}

	out = 0;
	for (i = 0; i < count; i++)
	{
		uint32_t at;
		float power;
		int k;

		if (!items[i].alive)
			continue;
		at = LT2_BAKE_LAMPS_AT + (first + out) * 16u;
		power = lt2_bake_luminance(items[i].rad) * items[i].area * 3.14159265f;
		for (k = 0; k < 3; k++)
		{
			lt2_bake_put(at + (uint32_t)k, items[i].c0[k]);
			lt2_bake_put(at + 4u + (uint32_t)k, items[i].e1[k]);
			lt2_bake_put(at + 8u + (uint32_t)k, items[i].e2[k]);
			lt2_bake_put(at + 12u + (uint32_t)k, items[i].rad[k]);
		}
		lamp_words[at + 3u] = items[i].kind_word;
		lt2_bake_put(at + 7u, items[i].area);
		lt2_bake_put(at + 11u, 0.0f);
		lt2_bake_put(at + 15u, power);
		if (has_replaced)
			replaced_io[out] = items[i].replaced;
		out++;
	}
	if (has_replaced && out < count)
		memset(replaced_io + out, 0, sizeof(float) * (size_t)(count - out));
	*count_io = out;
	free(items);
	free(edges);
	free(table);
	free(touched);
}

/* ---------- Conty & Kulla (2018) SAOH Light BVH (64-byte cache-line nodes) */

#define LT2_LAMP_BVH_MAGIC 0x4C425648u
#define LT2_LAMP_BVH_HEADER 16u
#define LT2_LAMP_BVH_NODE_WORDS 8u
#define LT2_LAMP_BVH_BINS 12
#define LT2_LAMP_BVH_PI 3.14159265358979323846f

struct lt2_bvh_cone
{
	float axis[3];
	float theta_o;
	float theta_e;
	int omni;
};

struct lt2_bvh_leaf
{
	float bmin[3], bmax[3], centroid[3];
	struct lt2_bvh_cone cone;
	float flux;
	uint32_t lamp;
};

struct lt2_bvh_bounds
{
	float bmin[3], bmax[3];
	struct lt2_bvh_cone cone;
	float flux;
	uint32_t count;
};

static void lt2_bvh_bounds_empty(struct lt2_bvh_bounds *b)
{
	b->bmin[0] = b->bmin[1] = b->bmin[2] = 1.0e30f;
	b->bmax[0] = b->bmax[1] = b->bmax[2] = -1.0e30f;
	b->cone.axis[0] = 0.0f;
	b->cone.axis[1] = 0.0f;
	b->cone.axis[2] = 1.0f;
	b->cone.theta_o = 0.0f;
	b->cone.theta_e = 0.0f;
	b->cone.omni = 0;
	b->flux = 0.0f;
	b->count = 0u;
}

static struct lt2_bvh_cone lt2_bvh_cone_union(struct lt2_bvh_cone a, float fa, struct lt2_bvh_cone b, float fb)
{
	struct lt2_bvh_cone out;
	float dot_ab, theta_d, theta_o, theta_r, ox, oy, oz, olen;

	if (!(fa > 0.0f))
		return b;
	if (!(fb > 0.0f))
		return a;
	out.theta_e = a.theta_e > b.theta_e ? a.theta_e : b.theta_e;
	if (a.omni || b.omni || a.theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f || b.theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f)
	{
		out.axis[0] = 0.0f;
		out.axis[1] = 0.0f;
		out.axis[2] = 1.0f;
		out.theta_o = LT2_LAMP_BVH_PI;
		out.theta_e = LT2_LAMP_BVH_PI;
		out.omni = 1;
		return out;
	}
	if (b.theta_o > a.theta_o)
	{
		struct lt2_bvh_cone tmp = a;

		a = b;
		b = tmp;
	}
	dot_ab = a.axis[0] * b.axis[0] + a.axis[1] * b.axis[1] + a.axis[2] * b.axis[2];
	if (dot_ab > 1.0f)
		dot_ab = 1.0f;
	else if (dot_ab < -1.0f)
		dot_ab = -1.0f;
	theta_d = acosf(dot_ab);
	if (fminf(theta_d + b.theta_o, LT2_LAMP_BVH_PI) <= a.theta_o + 1.0e-5f)
	{
		out.axis[0] = a.axis[0];
		out.axis[1] = a.axis[1];
		out.axis[2] = a.axis[2];
		out.theta_o = a.theta_o;
		out.omni = 0;
		return out;
	}
	theta_o = 0.5f * (a.theta_o + theta_d + b.theta_o);
	if (theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f)
	{
		out.axis[0] = 0.0f;
		out.axis[1] = 0.0f;
		out.axis[2] = 1.0f;
		out.theta_o = LT2_LAMP_BVH_PI;
		out.theta_e = LT2_LAMP_BVH_PI;
		out.omni = 1;
		return out;
	}
	theta_r = theta_o - a.theta_o;
	ox = b.axis[0] - a.axis[0] * dot_ab;
	oy = b.axis[1] - a.axis[1] * dot_ab;
	oz = b.axis[2] - a.axis[2] * dot_ab;
	olen = sqrtf(ox * ox + oy * oy + oz * oz);
	if (olen > 1.0e-6f)
	{
		float c = cosf(theta_r), s = sinf(theta_r) / olen, nlen;

		out.axis[0] = a.axis[0] * c + ox * s;
		out.axis[1] = a.axis[1] * c + oy * s;
		out.axis[2] = a.axis[2] * c + oz * s;
		nlen = sqrtf(out.axis[0] * out.axis[0] + out.axis[1] * out.axis[1] + out.axis[2] * out.axis[2]);
		if (nlen > 1.0e-6f)
		{
			out.axis[0] /= nlen;
			out.axis[1] /= nlen;
			out.axis[2] /= nlen;
		}
	}
	else
	{
		float ux = fabsf(a.axis[0]) < 0.9f ? 1.0f : 0.0f;
		float uy = fabsf(a.axis[0]) < 0.9f ? 0.0f : 1.0f;
		float px = a.axis[1] * 0.0f - a.axis[2] * uy;
		float py = a.axis[2] * ux - a.axis[0] * 0.0f;
		float pz = a.axis[0] * uy - a.axis[1] * ux;
		float plen = sqrtf(px * px + py * py + pz * pz);
		float c = cosf(theta_r), s = plen > 1.0e-6f ? sinf(theta_r) / plen : 0.0f;

		out.axis[0] = a.axis[0] * c + px * s;
		out.axis[1] = a.axis[1] * c + py * s;
		out.axis[2] = a.axis[2] * c + pz * s;
	}
	out.theta_o = theta_o;
	out.omni = 0;
	return out;
}

static void lt2_bvh_bounds_add(struct lt2_bvh_bounds *b, const struct lt2_bvh_leaf *leaf)
{
	int k;

	for (k = 0; k < 3; k++)
	{
		if (leaf->bmin[k] < b->bmin[k])
			b->bmin[k] = leaf->bmin[k];
		if (leaf->bmax[k] > b->bmax[k])
			b->bmax[k] = leaf->bmax[k];
	}
	b->cone = lt2_bvh_cone_union(b->cone, b->flux, leaf->cone, leaf->flux);
	b->flux += leaf->flux;
	b->count++;
}

static void lt2_bvh_bounds_merge(struct lt2_bvh_bounds *dst, const struct lt2_bvh_bounds *src)
{
	int k;

	if (!src->count)
		return;
	for (k = 0; k < 3; k++)
	{
		if (src->bmin[k] < dst->bmin[k])
			dst->bmin[k] = src->bmin[k];
		if (src->bmax[k] > dst->bmax[k])
			dst->bmax[k] = src->bmax[k];
	}
	dst->cone = lt2_bvh_cone_union(dst->cone, dst->flux, src->cone, src->flux);
	dst->flux += src->flux;
	dst->count += src->count;
}

static float lt2_bvh_saoh_cost(const struct lt2_bvh_bounds *b)
{
	float ex, ey, ez, area, m_omega;

	if (!b->count || !(b->flux > 0.0f))
		return 0.0f;
	ex = fmaxf(b->bmax[0] - b->bmin[0], 0.0f);
	ey = fmaxf(b->bmax[1] - b->bmin[1], 0.0f);
	ez = fmaxf(b->bmax[2] - b->bmin[2], 0.0f);
	area = 2.0f * (ex * ey + ey * ez + ez * ex) + 1.0e-3f;
	if (b->cone.omni || b->cone.theta_o >= LT2_LAMP_BVH_PI - 1.0e-4f)
		m_omega = 4.0f * LT2_LAMP_BVH_PI;
	else
	{
		float to = b->cone.theta_o;
		float tw = fminf(to + b->cone.theta_e, LT2_LAMP_BVH_PI);
		float sto = sinf(to), cto = cosf(to);

		m_omega = 2.0f * LT2_LAMP_BVH_PI * (1.0f - cto) +
			0.5f * LT2_LAMP_BVH_PI * (2.0f * tw * sto - cosf(to - 2.0f * tw) - 2.0f * to * sto + cto);
		if (!(m_omega > 1.0e-4f))
			m_omega = 1.0e-4f;
	}
	return b->flux * area * m_omega;
}

static void lt2_bvh_put_f(uint32_t *words, uint32_t at, float v)
{
	memcpy(words + at, &v, sizeof(v));
}

static uint32_t lt2_bvh_pack_snorm2x16(float x, float y)
{
	float cx = x < -1.0f ? -1.0f : (x > 1.0f ? 1.0f : x);
	float cy = y < -1.0f ? -1.0f : (y > 1.0f ? 1.0f : y);
	int32_t ix = (int32_t)(cx * 32767.0f + (cx >= 0.0f ? 0.5f : -0.5f));
	int32_t iy = (int32_t)(cy * 32767.0f + (cy >= 0.0f ? 0.5f : -0.5f));

	return ((uint32_t)(uint16_t)(int16_t)ix) | (((uint32_t)(uint16_t)(int16_t)iy) << 16u);
}

static uint32_t lt2_bvh_oct_encode(const float a[3])
{
	float l1 = fabsf(a[0]) + fabsf(a[1]) + fabsf(a[2]);
	float x = l1 > 1.0e-12f ? a[0] / l1 : 0.0f;
	float y = l1 > 1.0e-12f ? a[1] / l1 : 0.0f;

	if (a[2] < 0.0f)
	{
		float ox = (1.0f - fabsf(y)) * (x >= 0.0f ? 1.0f : -1.0f);
		float oy = (1.0f - fabsf(x)) * (y >= 0.0f ? 1.0f : -1.0f);

		x = ox;
		y = oy;
	}
	return lt2_bvh_pack_snorm2x16(x, y);
}

static uint16_t lt2_bvh_f32_to_f16_ceil(float x)
{
	uint32_t bits, mant;
	int exp;

	if (!(x > 0.0f))
		return 0u;
	if (x >= 65504.0f)
		return 0x7BFFu;
	memcpy(&bits, &x, sizeof(bits));
	exp = (int)((bits >> 23u) & 0xFFu) - 127;
	mant = bits & 0x7FFFFFu;
	if (exp >= -14)
	{
		uint32_t h_exp = (uint32_t)(exp + 15);
		uint32_t h_mant = mant >> 13u;

		if ((mant & 0x1FFFu) != 0u)
		{
			h_mant++;
			if (h_mant >= 0x400u)
			{
				h_mant = 0u;
				h_exp++;
			}
		}
		if (h_exp >= 31u)
			return 0x7BFFu;
		return (uint16_t)((h_exp << 10u) | h_mant);
	}
	if (exp < -24)
		return 0x0001u;
	{
		uint32_t rshift = (uint32_t)(-1 - exp);
		uint32_t full_mant = 0x800000u | mant;
		uint32_t h_mant = full_mant >> rshift;
		uint32_t rem_mask = (1u << rshift) - 1u;

		if ((full_mant & rem_mask) != 0u)
			h_mant++;
		return (uint16_t)h_mant;
	}
}

static uint32_t lt2_bvh_build_recursive(const struct lt2_bvh_leaf *leaves, uint32_t *order,
	uint32_t start, uint32_t end, uint32_t *out_words, uint32_t *out_extents, uint32_t *node_cursor)
{
	struct lt2_bvh_bounds whole;
	uint32_t node_idx = (*node_cursor)++;
	uint32_t base = LT2_LAMP_BVH_HEADER + node_idx * LT2_LAMP_BVH_NODE_WORDS;
	uint32_t n = end - start, i;
	float cx, cy, cz, ex, ey, ez, radius;
	int is_omni;

	lt2_bvh_bounds_empty(&whole);
	for (i = start; i < end; i++)
		lt2_bvh_bounds_add(&whole, &leaves[order[i]]);

	/* Compact 32-byte (8-word) L1-friendly node layout (kept ABI-compatible with lt2_reflect.glsl):
	   w0..w3: bounding sphere (center.xyz, radius)
	   w4:     total flux
	   w5:     octahedral-encoded emission cone axis (snorm2x16)
	   w6:     packed (sin(theta_o), cos(theta_e)) (snorm2x16)
	   w7:     bit 31 = is_leaf, bit 30 = omni; leaf: lamp index [0..29]; internal: left [0..14] | right [15..29]
	   Tight AABB half-extents (conservative fp16 round-up) are stored in a parallel 2-word/node table at header[7]. */
	cx = 0.5f * (whole.bmin[0] + whole.bmax[0]);
	cy = 0.5f * (whole.bmin[1] + whole.bmax[1]);
	cz = 0.5f * (whole.bmin[2] + whole.bmax[2]);
	ex = fmaxf(whole.bmax[0] - cx, cx - whole.bmin[0]);
	ey = fmaxf(whole.bmax[1] - cy, cy - whole.bmin[1]);
	ez = fmaxf(whole.bmax[2] - cz, cz - whole.bmin[2]);
	if (!(ex > 0.0f))
		ex = 0.0f;
	if (!(ey > 0.0f))
		ey = 0.0f;
	if (!(ez > 0.0f))
		ez = 0.0f;
	radius = sqrtf(ex * ex + ey * ey + ez * ez);
	is_omni = whole.cone.omni ||
		whole.cone.theta_o >= 0.5f * LT2_LAMP_BVH_PI - 1.0e-4f ||
		whole.cone.theta_o + whole.cone.theta_e >= LT2_LAMP_BVH_PI - 1.0e-4f;
	lt2_bvh_put_f(out_words, base + 0u, cx);
	lt2_bvh_put_f(out_words, base + 1u, cy);
	lt2_bvh_put_f(out_words, base + 2u, cz);
	lt2_bvh_put_f(out_words, base + 3u, radius);
	lt2_bvh_put_f(out_words, base + 4u, whole.flux);
	out_words[base + 5u] = lt2_bvh_oct_encode(whole.cone.axis);
	out_words[base + 6u] = lt2_bvh_pack_snorm2x16(
		is_omni ? 1.0f : sinf(whole.cone.theta_o),
		is_omni ? -1.0f : cosf(whole.cone.theta_e));
	if (out_extents)
	{
		uint32_t hx = (uint32_t)lt2_bvh_f32_to_f16_ceil(ex);
		uint32_t hy = (uint32_t)lt2_bvh_f32_to_f16_ceil(ey);
		uint32_t hz = (uint32_t)lt2_bvh_f32_to_f16_ceil(ez);

		out_extents[node_idx * 2u + 0u] = hx | (hy << 16u);
		out_extents[node_idx * 2u + 1u] = hz;
	}

	if (n == 1u)
	{
		out_words[base + 7u] = 0x80000000u | (is_omni ? 0x40000000u : 0u) |
			(leaves[order[start]].lamp & 0x3FFFFFFFu);
		return node_idx;
	}

	{
		float cmin[3] = { 1.0e30f, 1.0e30f, 1.0e30f };
		float cmax[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
		float best_cost = 1.0e38f;
		int best_axis = -1, best_split = -1, axis;
		uint32_t mid = start + n / 2u;

		for (i = start; i < end; i++)
		{
			const float *c = leaves[order[i]].centroid;
			int k;

			for (k = 0; k < 3; k++)
			{
				if (c[k] < cmin[k])
					cmin[k] = c[k];
				if (c[k] > cmax[k])
					cmax[k] = c[k];
			}
		}
		for (axis = 0; axis < 3; axis++)
		{
			float span = cmax[axis] - cmin[axis];
			struct lt2_bvh_bounds bins[LT2_LAMP_BVH_BINS];
			struct lt2_bvh_bounds prefix[LT2_LAMP_BVH_BINS - 1];
			struct lt2_bvh_bounds suffix;
			float inv_span;
			int b;

			if (!(span > 1.0e-4f))
				continue;
			inv_span = (float)LT2_LAMP_BVH_BINS / span;
			for (b = 0; b < LT2_LAMP_BVH_BINS; b++)
				lt2_bvh_bounds_empty(&bins[b]);
			for (i = start; i < end; i++)
			{
				int bi = (int)((leaves[order[i]].centroid[axis] - cmin[axis]) * inv_span);

				if (bi < 0)
					bi = 0;
				else if (bi >= LT2_LAMP_BVH_BINS)
					bi = LT2_LAMP_BVH_BINS - 1;
				lt2_bvh_bounds_add(&bins[bi], &leaves[order[i]]);
			}
			lt2_bvh_bounds_empty(&suffix);
			for (b = 0; b < LT2_LAMP_BVH_BINS - 1; b++)
			{
				if (b == 0)
					prefix[b] = bins[0];
				else
				{
					prefix[b] = prefix[b - 1];
					lt2_bvh_bounds_merge(&prefix[b], &bins[b]);
				}
			}
			for (b = LT2_LAMP_BVH_BINS - 1; b >= 1; b--)
			{
				float cost;

				lt2_bvh_bounds_merge(&suffix, &bins[b]);
				if (!prefix[b - 1].count || !suffix.count)
					continue;
				cost = lt2_bvh_saoh_cost(&prefix[b - 1]) + lt2_bvh_saoh_cost(&suffix);
				if (cost < best_cost)
				{
					best_cost = cost;
					best_axis = axis;
					best_split = b;
				}
			}
		}
		if (best_axis >= 0)
		{
			float span = cmax[best_axis] - cmin[best_axis];
			float inv_span = (float)LT2_LAMP_BVH_BINS / span;
			uint32_t lo = start, hi = end;

			while (lo < hi)
			{
				int bi = (int)((leaves[order[lo]].centroid[best_axis] - cmin[best_axis]) * inv_span);

				if (bi < 0)
					bi = 0;
				else if (bi >= LT2_LAMP_BVH_BINS)
					bi = LT2_LAMP_BVH_BINS - 1;
				if (bi < best_split)
					lo++;
				else
				{
					uint32_t tmp = order[lo];

					hi--;
					order[lo] = order[hi];
					order[hi] = tmp;
				}
			}
			if (lo > start && lo < end)
				mid = lo;
		}
		{
			uint32_t left = lt2_bvh_build_recursive(leaves, order, start, mid, out_words, out_extents, node_cursor);
			uint32_t right = lt2_bvh_build_recursive(leaves, order, mid, end, out_words, out_extents, node_cursor);

			out_words[base + 7u] = (is_omni ? 0x40000000u : 0u) |
				(left & 0x7FFFu) | ((right & 0x7FFFu) << 15u);
		}
	}
	return node_idx;
}

static uint64_t lt2_bvh_assign_subtrees(uint32_t *out_words, uint32_t node_idx, int depth,
	uint32_t *next_sid, int cur_sid, uint32_t node_masks_at, uint8_t *lamp_sids, uint32_t lamp_count)
{
	uint32_t base = LT2_LAMP_BVH_HEADER + node_idx * LT2_LAMP_BVH_NODE_WORDS;
	uint32_t meta = out_words[base + 7u];
	int is_leaf = (meta & 0x80000000u) != 0u;
	uint64_t mask;

	if (cur_sid < 0 && (depth >= 6 || is_leaf))
	{
		cur_sid = (int)(*next_sid < 63u ? (*next_sid)++ : 63u);
	}
	if (is_leaf)
	{
		uint32_t lamp = meta & 0x3FFFFFFFu;
		uint32_t sid = (uint32_t)(cur_sid >= 0 ? cur_sid : 0);

		if (lamp < lamp_count)
			lamp_sids[lamp] = (uint8_t)sid;
		mask = (uint64_t)1u << sid;
	}
	else
	{
		uint32_t left = meta & 0x7FFFu;
		uint32_t right = (meta >> 15u) & 0x7FFFu;
		uint64_t ml = lt2_bvh_assign_subtrees(out_words, left, depth + 1, next_sid, cur_sid,
			node_masks_at, lamp_sids, lamp_count);
		uint64_t mr = lt2_bvh_assign_subtrees(out_words, right, depth + 1, next_sid, cur_sid,
			node_masks_at, lamp_sids, lamp_count);

		mask = ml | mr;
	}
	out_words[node_masks_at + node_idx * 2u + 0u] = (uint32_t)(mask & 0xFFFFFFFFu);
	out_words[node_masks_at + node_idx * 2u + 1u] = (uint32_t)(mask >> 32u);
	return mask;
}

static void lt2_bvh_assign_cluster_masks(uint32_t *out_words, uint32_t node_idx,
	uint32_t cluster_masks_at, const uint32_t (*lamp_cmasks)[PT_PVS_MASK_WORDS],
	uint32_t lamp_count, uint32_t out_mask[PT_PVS_MASK_WORDS])
{
	uint32_t base = LT2_LAMP_BVH_HEADER + node_idx * LT2_LAMP_BVH_NODE_WORDS;
	uint32_t meta = out_words[base + 7u];
	int is_leaf = (meta & 0x80000000u) != 0u;
	uint32_t w;

	if (is_leaf)
	{
		uint32_t lamp = meta & 0x3FFFFFFFu;

		if (lamp < lamp_count)
		{
			for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
				out_mask[w] = lamp_cmasks[lamp][w];
		}
		else
		{
			for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
				out_mask[w] = 0xFFFFFFFFu;
		}
	}
	else
	{
		uint32_t left = meta & 0x7FFFu;
		uint32_t right = (meta >> 15u) & 0x7FFFu;
		uint32_t ml[PT_PVS_MASK_WORDS], mr[PT_PVS_MASK_WORDS];

		lt2_bvh_assign_cluster_masks(out_words, left, cluster_masks_at, lamp_cmasks, lamp_count, ml);
		lt2_bvh_assign_cluster_masks(out_words, right, cluster_masks_at, lamp_cmasks, lamp_count, mr);
		for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
			out_mask[w] = ml[w] | mr[w];
	}
	for (w = 0u; w < PT_PVS_MASK_WORDS; w++)
		out_words[cluster_masks_at + node_idx * PT_PVS_MASK_WORDS + w] = out_mask[w];
}

static void lt2_bake_lamp_bvh_build(void)
{
	const struct xgpu_vulkan_lt2_light *still_lights = NULL;
	int still_count = xgpu_vulkan_lt2_lights_still(&still_lights);
	uint32_t count = bake.lamp_count;
	uint32_t max_nodes = count > 0u ? (2u * count - 1u) : 0u;
	uint32_t lamp_sub_words = (count + 3u) / 4u;
	uint32_t need_words = LT2_LAMP_BVH_HEADER + max_nodes * LT2_LAMP_BVH_NODE_WORDS +
		max_nodes * 2u + lamp_sub_words + max_nodes * 2u + max_nodes * PT_PVS_MASK_WORDS;
	struct lt2_bvh_leaf *leaves = NULL;
	uint32_t *order = NULL;
	uint32_t *node_extents = NULL;
	uint32_t (*lamp_cmasks)[PT_PVS_MASK_WORDS] = NULL;
	int pvs_ready = pt_cluster_pvs_ready();
	uint32_t active = 0u, k, node_cursor = 0u, pvs_matched = 0u;
	uint32_t probe_stride = count > 8u ? (count / 8u) : 1u;

	while (still_count > 0 && still_lights->axis[3] == LT2_LIGHT_SUN)
	{
		still_lights++;
		still_count--;
	}
	if (need_words > bake.lamp_bvh_room)
	{
		uint32_t *grown = realloc(bake.lamp_bvh_words, (size_t)need_words * sizeof(uint32_t));

		if (!grown)
			return;
		bake.lamp_bvh_words = grown;
		bake.lamp_bvh_room = need_words;
	}
	memset(bake.lamp_bvh_words, 0, sizeof(uint32_t) * LT2_LAMP_BVH_HEADER);
	bake.lamp_bvh_words[0] = LT2_LAMP_BVH_MAGIC;
	bake.lamp_bvh_words[1] = count;
	bake.lamp_bvh_words[2] = 0u;
	bake.lamp_bvh_words[3] = 0u;
	bake.lamp_bvh_nodes = 0u;
	bake.lamp_bvh_used = LT2_LAMP_BVH_HEADER;
	bake.lamp_bvh_uploaded = 0;
	bake.lamp_bvh_pvs_gen = pt_cluster_pvs_generation();
	bake.lamp_bvh_pvs_matched = 0;
	bake.lamp_bvh_probe_count = 0u;

	if (!count || max_nodes > 32767u)
		return;
	leaves = malloc((size_t)count * sizeof(*leaves));
	order = malloc((size_t)count * sizeof(*order));
	node_extents = malloc((size_t)max_nodes * 2u * sizeof(uint32_t));
	if (!leaves || !order)
	{
		free(node_extents);
		free(leaves);
		free(order);
		return;
	}
	if (pvs_ready)
	{
		lamp_cmasks = malloc((size_t)count * sizeof(*lamp_cmasks));
		if (lamp_cmasks)
			memset(lamp_cmasks, 0xFF, (size_t)count * sizeof(*lamp_cmasks));
	}
	for (k = 0u; k < count; k++)
	{
		uint32_t at = LT2_BAKE_LAMPS_AT + k * 16u;
		uint32_t kind_word = lamp_words[at + 3u];
		uint32_t kind = kind_word & ((1u << LT2_BAKE_LAMP_KIND_BITS) - 1u);
		uint32_t base_kind = kind & LT2_BAKE_LAMP_BASE_MASK;
		int is_quad = (kind & LT2_BAKE_LAMP_QUAD) != 0u;
		float power = lt2_bake_get(at + 15u);
		struct lt2_bvh_leaf leaf;
		float probe_pos[3];
		int c;

		if (!(power > 0.0f) || !isfinite(power))
			continue;
		memset(&leaf, 0, sizeof(leaf));
		leaf.flux = power;
		leaf.lamp = k;
		if (base_kind == LT2_BAKE_LAMP_TRIANGLE || base_kind == LT2_BAKE_LAMP_FIXTURE)
		{
			float p0[3], e1[3], e2[3], p1[3], p2[3], p3[3], lit[3], nlen;
			float center_scale = is_quad ? 0.5f : (1.0f / 3.0f);

			for (c = 0; c < 3; c++)
			{
				p0[c] = lt2_bake_get(at + (uint32_t)c);
				e1[c] = lt2_bake_get(at + 4u + (uint32_t)c);
				e2[c] = lt2_bake_get(at + 8u + (uint32_t)c);
				p1[c] = p0[c] + e1[c];
				p2[c] = p0[c] + e2[c];
				p3[c] = p0[c] + e1[c] + e2[c];
				probe_pos[c] = p0[c] + center_scale * (e1[c] + e2[c]);
				leaf.bmin[c] = fminf(p0[c], fminf(p1[c], p2[c]));
				leaf.bmax[c] = fmaxf(p0[c], fmaxf(p1[c], p2[c]));
				if (is_quad)
				{
					leaf.bmin[c] = fminf(leaf.bmin[c], p3[c]);
					leaf.bmax[c] = fmaxf(leaf.bmax[c], p3[c]);
				}
			}
			lit[0] = e1[1] * e2[2] - e1[2] * e2[1];
			lit[1] = e1[2] * e2[0] - e1[0] * e2[2];
			lit[2] = e1[0] * e2[1] - e1[1] * e2[0];
			nlen = sqrtf(lit[0] * lit[0] + lit[1] * lit[1] + lit[2] * lit[2]);
			if (nlen > 1.0e-12f)
			{
				leaf.cone.axis[0] = lit[0] / nlen;
				leaf.cone.axis[1] = lit[1] / nlen;
				leaf.cone.axis[2] = lit[2] / nlen;
				leaf.cone.theta_o = 0.0f;
				leaf.cone.theta_e = 0.5f * LT2_LAMP_BVH_PI;
				leaf.cone.omni = 0;
				if (base_kind == LT2_BAKE_LAMP_FIXTURE)
				{
					float lift = (float)(kind_word >> LT2_BAKE_LAMP_KIND_BITS) * LT2_BAKE_LAMP_LIFT_UNIT + 0.08f;

					for (c = 0; c < 3; c++)
					{
						float back = -leaf.cone.axis[c] * lift;

						if (back < 0.0f)
							leaf.bmin[c] += back;
						else
							leaf.bmax[c] += back;
					}
					/* Fixtures only illuminate their own mount (~lift + 0.06 wu) before fading to zero;
					   scale their far-field BVH flux so recessed trim fixtures don't starve real room spotlights. */
					leaf.flux *= 0.25f;
					leaf.cone.theta_e = 0.5f * LT2_LAMP_BVH_PI + 0.25f;
				}
			}
			else
			{
				leaf.cone.axis[2] = 1.0f;
				leaf.cone.theta_o = LT2_LAMP_BVH_PI;
				leaf.cone.theta_e = LT2_LAMP_BVH_PI;
				leaf.cone.omni = 1;
			}
		}
		else
		{
			uint32_t which = lamp_words[at + 4u];
			const struct xgpu_vulkan_lt2_light *l;
			int shape;
			float rad;

			if (!still_lights || which >= (uint32_t)still_count)
				continue;
			l = &still_lights[which];
			shape = (int)(l->axis[3] + 0.5f);
			rad = fmaxf(l->extent[0], 0.05f);
			for (c = 0; c < 3; c++)
			{
				float pad = rad;

				if (shape == LT2_LIGHT_LINE)
					pad += fabsf(l->axis[c]) * fmaxf(l->extent[2], 0.0f);
				else if (shape == LT2_LIGHT_PANEL)
					pad += fmaxf(l->extent[0], l->extent[1]);
				probe_pos[c] = l->position[c];
				leaf.bmin[c] = l->position[c] - pad;
				leaf.bmax[c] = l->position[c] + pad;
			}
			if (shape == LT2_LIGHT_SPOT && l->colour[3] > -0.99f)
			{
				float alen = sqrtf(l->axis[0] * l->axis[0] + l->axis[1] * l->axis[1] + l->axis[2] * l->axis[2]);
				float ocos = l->colour[3] > 1.0f ? 1.0f : (l->colour[3] < -1.0f ? -1.0f : l->colour[3]);

				if (alen > 1.0e-6f)
				{
					leaf.cone.axis[0] = l->axis[0] / alen;
					leaf.cone.axis[1] = l->axis[1] / alen;
					leaf.cone.axis[2] = l->axis[2] / alen;
					leaf.cone.theta_o = 0.0f;
					leaf.cone.theta_e = acosf(ocos);
					leaf.cone.omni = 0;
				}
				else
				{
					leaf.cone.axis[2] = 1.0f;
					leaf.cone.theta_o = LT2_LAMP_BVH_PI;
					leaf.cone.theta_e = LT2_LAMP_BVH_PI;
					leaf.cone.omni = 1;
				}
			}
			else
			{
				leaf.cone.axis[2] = 1.0f;
				leaf.cone.theta_o = LT2_LAMP_BVH_PI;
				leaf.cone.theta_e = LT2_LAMP_BVH_PI;
				leaf.cone.omni = 1;
			}
		}
		for (c = 0; c < 3; c++)
			leaf.centroid[c] = 0.5f * (leaf.bmin[c] + leaf.bmax[c]);
		if (bake.lamp_bvh_probe_count < 8u && (k % probe_stride) == 0u)
		{
			float *dst = bake.lamp_bvh_probes[bake.lamp_bvh_probe_count++];

			dst[0] = probe_pos[0];
			dst[1] = probe_pos[1];
			dst[2] = probe_pos[2];
			dst[3] = leaf.cone.omni ? 0.0f : leaf.cone.axis[0];
			dst[4] = leaf.cone.omni ? 0.0f : leaf.cone.axis[1];
			dst[5] = leaf.cone.omni ? 0.0f : leaf.cone.axis[2];
		}
		if (lamp_cmasks)
		{
			int cid = pt_cluster_at_lamp(probe_pos, leaf.cone.omni ? NULL : leaf.cone.axis);

			if (cid >= 0 && (uint32_t)cid < PT_PVS_MAX_CLUSTERS)
			{
				uint32_t bit = (uint32_t)cid;

				memset(lamp_cmasks[k], 0, sizeof(lamp_cmasks[k]));
				lamp_cmasks[k][bit >> 5u] = 1u << (bit & 31u);
				pvs_matched++;
			}
			else
			{
				memset(lamp_cmasks[k], 0xFF, sizeof(lamp_cmasks[k]));
			}
		}
		order[active] = active;
		leaves[active] = leaf;
		active++;
	}
	if (active > 0u)
	{
		uint32_t root = lt2_bvh_build_recursive(leaves, order, 0u, active, bake.lamp_bvh_words,
			node_extents, &node_cursor);
		uint32_t node_masks_at = LT2_LAMP_BVH_HEADER + node_cursor * LT2_LAMP_BVH_NODE_WORDS;
		uint32_t lamp_sub_at = node_masks_at + node_cursor * 2u;
		uint8_t *lamp_sids = calloc(count, sizeof(uint8_t));

		bake.lamp_bvh_words[2] = node_cursor;
		bake.lamp_bvh_words[3] = root;
		bake.lamp_bvh_words[4] = 0u;
		bake.lamp_bvh_words[5] = 0u;
		bake.lamp_bvh_words[6] = 0u;
		bake.lamp_bvh_words[7] = 0u;
		bake.lamp_bvh_words[8] = 0u;
		bake.lamp_bvh_nodes = node_cursor;
		if (lamp_sids)
		{
			uint32_t next_sid = 0u, w;

			lt2_bvh_assign_subtrees(bake.lamp_bvh_words, root, 0, &next_sid, -1,
				node_masks_at, lamp_sids, count);
			for (w = 0u; w < lamp_sub_words; w++)
			{
				uint32_t base_k = w * 4u, packed = 0u, b;

				for (b = 0u; b < 4u && base_k + b < count; b++)
					packed |= ((uint32_t)lamp_sids[base_k + b]) << (b * 8u);
				bake.lamp_bvh_words[lamp_sub_at + w] = packed;
			}
			bake.lamp_bvh_words[4] = node_masks_at;
			bake.lamp_bvh_words[5] = lamp_sub_at;
			bake.lamp_bvh_used = lamp_sub_at + lamp_sub_words;
			free(lamp_sids);
		}
		else
		{
			bake.lamp_bvh_used = node_masks_at;
		}
		if (node_extents)
		{
			uint32_t node_extents_at = bake.lamp_bvh_used;

			memcpy(bake.lamp_bvh_words + node_extents_at, node_extents,
				(size_t)node_cursor * 2u * sizeof(uint32_t));
			bake.lamp_bvh_words[7] = node_extents_at;
			bake.lamp_bvh_used = node_extents_at + node_cursor * 2u;
		}
		if (lamp_cmasks && pvs_matched > 0u)
		{
			uint32_t cluster_masks_at = bake.lamp_bvh_used;
			uint32_t root_cmask[PT_PVS_MASK_WORDS];
			uint32_t active_pvs_words = (pt_cluster_pvs_count() + 31u) / 32u;

			if (active_pvs_words == 0u)
				active_pvs_words = 1u;
			else if (active_pvs_words > PT_PVS_MASK_WORDS)
				active_pvs_words = PT_PVS_MASK_WORDS;
			lt2_bvh_assign_cluster_masks(bake.lamp_bvh_words, root, cluster_masks_at,
				(const uint32_t (*)[PT_PVS_MASK_WORDS])lamp_cmasks, count, root_cmask);
			bake.lamp_bvh_words[6] = cluster_masks_at;
			bake.lamp_bvh_words[8] = active_pvs_words;
			bake.lamp_bvh_used = cluster_masks_at + node_cursor * PT_PVS_MASK_WORDS;
			bake.lamp_bvh_pvs_matched = 1;
		}
	}
	free(lamp_cmasks);
	free(node_extents);
	free(leaves);
	free(order);
}

/* The world grid samples local lamps and tests structure visibility. The
sky and suns share the upload, but their presence can change from one view
to the next without changing a single grid cell. Include the local rows
indirected by STILL records, whose lamp entries contain only index and power. */
static void lt2_bake_grid_update(void)
{
	const struct xgpu_vulkan_lt2_light *lights;
	uint64_t key[2];
	int count = xgpu_vulkan_lt2_lights_still(&lights);

	while (count > 0 && lights->axis[3] == LT2_LIGHT_SUN)
	{
		lights++;
		count--;
	}
	lt2_bake_hash_start(key);
	lt2_bake_hash(key, &bake.lamp_count, sizeof(bake.lamp_count));
	lt2_bake_hash(key, lamp_words + LT2_BAKE_LAMPS_AT, sizeof(uint32_t) * 16u * bake.lamp_count);
	if (count > 0)
		lt2_bake_hash(key, lights, sizeof(*lights) * (size_t)count);
	if (memcmp(key, bake.grid_key, sizeof(key)) || !bake.lamp_bvh_words ||
		bake.lamp_bvh_pvs_gen != pt_cluster_pvs_generation())
	{
		memcpy(bake.grid_key, key, sizeof(key));
		bake.grid_generation++;
		lt2_bake_lamp_bvh_build();
	}
}

static void lt2_bake_lamps_make(void)
{
	const struct xgpu_vulkan_lt_emitter *emitters;
	int count = 0, groups = 0, solved = 0, version = 0, index, lit_count;
	uint32_t marks[3], lamp, glows_from, obj_glows_from, sec_count, orig_area = 0;
	uint64_t part[2];

	memcpy(bake.parts_before, bake.parts, sizeof(bake.parts));
	memcpy(bake.parts_hash_before, bake.parts_hash, sizeof(bake.parts_hash));
	memset(lamp_words, 0, sizeof(uint32_t) * LT2_BAKE_LAMPS_AT);
	bake.lamp_count = 0;
	emitters = xgpu_vulkan_lt_emitters(&count, &groups, &solved, &version);
	lt2_bake_glows_decide(emitters, count);
	for (index = 0; emitters && index < count; index++)
	{
		const struct xgpu_vulkan_lt_emitter *emitter = &emitters[index];
		float e1[3], e2[3];
		int k;

		/* (a structure glow outshines it: the glow's light in its place) */
		if (index < emitter_room && emitter_outshone[index])
			continue;

		float ac0[3], ae1[3], ae2[3];
		uint32_t anim_extra;

		for (k = 0; k < 3; k++)
		{
			e1[k] = emitter->corners[3 + k] - emitter->corners[k];
			e2[k] = emitter->corners[6 + k] - emitter->corners[k];
		}
		anim_extra = xgpu_vulkan_rt_match_animated_emitter(emitter->corners, ac0, ae1, ae2);
		if (anim_extra)
		{
			if (lt2_bake_triangle(ac0, ae1, ae2, emitter->radiance))
				lamp_words[LT2_BAKE_LAMPS_AT + (bake.lamp_count - 1u) * 16u + 3u] |= anim_extra;
		}
		else
		{
			(void)lt2_bake_triangle(emitter->corners, e1, e2, emitter->radiance);
		}
	}
	sec_count = bake.lamp_count;
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(0u, &sec_count, NULL);
	bake.lamp_count = sec_count;
	marks[0] = bake.lamp_count;
	/* (the glows measured: the self-illuminated lamps no glow outshines,
	at the tool's light, from the glows' list, which holds them) */
	if (bake.remaster && bake.glows_measured)
	{
		for (index = 0; index < bake.glow_senv; index++)
			if (glow_list[index][15] > 0.0f && !glow_lit[index])
				if (lt2_bake_triangle(glow_list[index], glow_list[index] + 4, glow_list[index] + 8,
					glow_list[index] + 12))
					lt2_bake_tag_animated_triangle(glow_list[index]);
		lit_count = 0;
	}
	else if (bake.remaster && bake.glow_list_made == bake.made && bake.glow_senv > 0)
	{
		/* Cold first-ever BSP visit before GPU glow readback completes: synthesize
		immediate provisional Frame-0 glow lamps from glow_list's tag radiance and
		materials.toml glow_light so Frame 0 never drops structure glows to 0. */
		for (index = 0; index < bake.glow_senv; index++)
		{
			const float *g = glow_list[index];
			uint32_t mat;
			float tag_lum, glow_gain, em_scale, prov_lum;
			int use_tag, k;

			if (!(g[7] > 0.0f))
				continue;
			memcpy(&mat, &g[11], sizeof(mat));
			tag_lum = g[15] > 0.0f ? lt2_bake_luminance(g + 12) : 0.0f;
			glow_gain = xgpu_vulkan_lt2_material_glow_light(mat);
			em_scale = xgpu_vulkan_lt2_material_emission_scale(mat);
			use_tag = tag_lum > 0.0f && bake.sources_only && xgpu_vulkan_lt2_material_pt_uses_tag_power(mat);
			prov_lum = bake.glow_emission * glow_gain * em_scale * 0.5f;
			if (!use_tag && glow_gain > 1.0f && prov_lum > tag_lum)
			{
				float rad[3];

				if (tag_lum > 0.0f)
				{
					float ratio = prov_lum / tag_lum;

					for (k = 0; k < 3; k++)
						rad[k] = g[12 + k] * ratio;
				}
				else
				{
					rad[0] = rad[1] = rad[2] = prov_lum;
				}
				if (lt2_bake_triangle(g, g + 4, g + 8, rad))
					lt2_bake_tag_animated_triangle(g);
				lt2_bake_glow_fixture(g, rad);
			}
			else if (g[15] > 0.0f && tag_lum > 0.0f)
			{
				if (lt2_bake_triangle(g, g + 4, g + 8, g + 12))
					lt2_bake_tag_animated_triangle(g);
			}
		}
		lit_count = 0;
	}
	else
	{
		/* (every one: the room grown to the count and they are taken again) */
		lit_count = xgpu_vulkan_rt_store_emitters(self_lit, self_lit ? self_lit_room : 0);
		if (lit_count > self_lit_room)
		{
			int room = self_lit_room ? self_lit_room : LT2_BAKE_SELF_LIT_FIRST;
			float (*grown)[16];

			while (room < lit_count)
				room *= 2;
			grown = realloc(self_lit, sizeof(*grown) * (size_t)room);
			if (grown)
			{
				self_lit = grown;
				self_lit_room = room;
			}
			lit_count = self_lit ? xgpu_vulkan_rt_store_emitters(self_lit, self_lit_room) : 0;
			if (lit_count > self_lit_room)
				lit_count = self_lit_room;
		}
	}
	for (index = 0; index < lit_count; index++)
		if (lt2_bake_triangle(self_lit[index], self_lit[index] + 4, self_lit[index] + 8, self_lit[index] + 12))
			lt2_bake_tag_animated_triangle(self_lit[index]);
	sec_count = bake.lamp_count - marks[0];
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(marks[0], &sec_count, NULL);
	bake.lamp_count = marks[0] + sec_count;
	/* (the glows, lit at their drawn radiance times the BSP's lamp ratio
	and their material's emission_scale: lt2_bake_glows; none with the
	Remaster's terms off, so that its bake holds no light of theirs, their
	bounce neither) */
	glows_from = bake.lamp_count;
	memset(lamp_replaced, 0, sizeof(lamp_replaced));
	for (index = 0; bake.remaster && bake.glows_measured && index < bake.glow_count; index++)
		if (glow_lit[index])
		{
			if (lt2_bake_triangle(glow_list[index], glow_list[index] + 4, glow_list[index] + 8, glow_light[index]))
			{
				lamp_replaced[bake.lamp_count - 1u - glows_from] = glow_replaced[index];
				if (index < bake.glow_senv)
					lt2_bake_tag_animated_triangle(glow_list[index]);
			}
			lt2_bake_glow_fixture(glow_list[index], glow_light[index]);
		}
	sec_count = bake.lamp_count - glows_from;
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(glows_from, &sec_count, lamp_replaced);
	bake.lamp_count = glows_from + sec_count;
	obj_glows_from = bake.lamp_count;
	/* (the still objects' glows, lit at what they draw times lane D's
	emission and their material's emission_scale: lt2_bake_object_glows; a
	two-sided or additive part both ways. With the glows apart from the
	anchor, as the structure's: none with the Remaster's terms off) */
	for (index = 0; bake.remaster && bake.object_glows_measured && index < bake.object_glow_count; index++)
	{
		const float *one = object_glow_list[index];
		uint32_t word;
		float radiance[3], scale;
		int channel;

		if (!(object_glow_drawn[index][3] > 0.0f))
			continue;
		memcpy(&word, one + 14, sizeof(word));
		scale = xgpu_vulkan_lt2_material_glow_light(word & 0xFFFFu) * xgpu_vulkan_lt2_material_emission_scale(word & 0xFFFFu);
		for (channel = 0; channel < 3; channel++)
			radiance[channel] = object_glow_drawn[index][channel] * scale;
		/* Cull negligible micro-glow triangles on still props (power < 5e-3, reach < ~2 wu)
		so thousands of dim prop decals never flood the DI alias table or light grid.
		The prop's surface emission still renders visually in the G-buffer and bounce hits. */
		{
			float c_x = one[5] * one[10] - one[6] * one[9];
			float c_y = one[6] * one[8] - one[4] * one[10];
			float c_z = one[4] * one[9] - one[5] * one[8];
			float tri_area = 0.5f * sqrtf(c_x * c_x + c_y * c_y + c_z * c_z);
			float tri_power = tri_area * lt2_bake_luminance(radiance) * 3.14159265f;

			if (!(tri_power >= 5.0e-3f))
				continue;
		}
		(void)lt2_bake_triangle(one, one + 4, one + 8, radiance);
		if (word >> 31)
		{
			float c1[3];

			for (channel = 0; channel < 3; channel++)
				c1[channel] = one[channel];
			(void)lt2_bake_triangle(c1, one + 8, one + 4, radiance);
		}
	}
	sec_count = bake.lamp_count - obj_glows_from;
	orig_area += sec_count;
	lt2_bake_lamps_merge_range(obj_glows_from, &sec_count, NULL);
	bake.lamp_count = obj_glows_from + sec_count;
	marks[1] = bake.lamp_count;
	if (bake.quad_merge && orig_area > 0u)
	{
		static uint32_t logged_orig = 0u, logged_merged = 0u, logged_quads = 0u;
		uint32_t quads = 0, tris = 0;

		for (lamp = 0; lamp < marks[1]; lamp++)
		{
			if ((lamp_words[LT2_BAKE_LAMPS_AT + lamp * 16u + 3u] & LT2_BAKE_LAMP_QUAD) != 0u)
				quads++;
			else
				tris++;
		}
		if (orig_area != logged_orig || marks[1] != logged_merged || quads != logged_quads)
		{
			logged_orig = orig_area;
			logged_merged = marks[1];
			logged_quads = quads;
			host_logf(HOST_LOG_INFO, "vulkan: lt2 lamps: merged %u -> %u (%u quads, %u tris)", orig_area, marks[1],
				quads, tris);
		}
	}
	lt2_bake_still_lights();
	lt2_bake_volume_spots_build();
	marks[2] = bake.lamp_count;
	lt2_bake_list_suns();
	bake.parts[0] = marks[0];
	bake.parts[1] = (uint32_t)version;
	bake.parts[2] = marks[1] - marks[0];
	bake.parts[3] = marks[2] - marks[1];
	bake.parts[4] = lamp_words[1] + lamp_words[3];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words + LT2_BAKE_LAMPS_AT, sizeof(uint32_t) * 16u * marks[0]);
	bake.parts_hash[0] = part[0];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words + LT2_BAKE_LAMPS_AT + 16u * marks[0], sizeof(uint32_t) * 16u * (marks[1] - marks[0]));
	bake.parts_hash[1] = part[0];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words + LT2_BAKE_LAMPS_AT + 16u * marks[1], sizeof(uint32_t) * 16u * (marks[2] - marks[1]));
	bake.parts_hash[2] = part[0];
	lt2_bake_hash_start(part);
	lt2_bake_hash(part, lamp_words, sizeof(uint32_t) * LT2_BAKE_LAMPS_AT);
	bake.parts_hash[3] = part[0];
	lamp_words[0] = bake.lamp_count;
	lt2_bake_alias();
	bake.lamp_used = LT2_BAKE_LAMPS_AT + bake.lamp_count * 18u;
	lt2_bake_hash_start(bake.lights);
	lt2_bake_hash(bake.lights, lamp_words, sizeof(uint32_t) * bake.lamp_used);
	/* (word 11 1 plus the share of its light the lightmap holds: a fixture's none) */
	for (lamp = glows_from; lamp < marks[1]; lamp++)
	{
		float mark = 1.0f + (lamp - glows_from < sizeof(lamp_replaced) / sizeof(lamp_replaced[0]) ?
			lamp_replaced[lamp - glows_from] : 0.0f);

		memcpy(&lamp_words[LT2_BAKE_LAMPS_AT + lamp * 16u + 11u], &mark, sizeof(mark));
	}
	bake.lamps_uploaded = 0;
}

/* what the lamps are made from, cheaply: the emitters' set's number and
presence, lane D's still lights and the list's suns, hashed (their words
read, not made) */
static uint64_t lt2_bake_inputs(void)
{
	const struct xgpu_vulkan_lt2_light *lights = NULL;
	const struct xgpu_stream_lt_light *list;
	int count = 0, groups = 0, solved = 0, version = 0, listed = 0, index;
	uint64_t hash[2];

	lt2_bake_hash_start(hash);
	(void)xgpu_vulkan_lt_emitters(&count, &groups, &solved, &version);
	lt2_bake_hash(hash, &version, sizeof(version));
	lt2_bake_hash(hash, &count, sizeof(count));
	count = xgpu_vulkan_lt2_lights_still(&lights);
	if (lights && count > 0)
		lt2_bake_hash(hash, lights, sizeof(*lights) * (size_t)count);
	list = xgpu_vulkan_lt_lights(xgpu_vulkan_lt_lights_window(), &listed, NULL);
	for (index = 0; list && index < listed; index++)
	{
		if (list[index].kind != XGPU_LT_LIGHT_DIRECTIONAL)
			continue;
		lt2_bake_hash(hash, list[index].forward, sizeof(list[index].forward));
		lt2_bake_hash(hash, list[index].power, sizeof(list[index].power));
		lt2_bake_hash(hash, &list[index].angular_diameter, sizeof(float));
		lt2_bake_hash(hash, &list[index].range, sizeof(float));
		lt2_bake_hash(hash, &list[index].flags, sizeof(uint32_t));
	}
	return hash[0] ^ (hash[1] << 1);
}

/* ---------- the disk cache */

/* the bake's own kernels */
static const char *const lt2_bake_kernels[] = { "lt2_bake.comp", "lt2_bake_clear.comp", "lt2_bake_freeze.comp",
	"lt2_bake_smooth.comp", "lt2_bake_stitch.comp", "lt2_bake_pack.comp", "lt2_bake_unpack.comp",
	"lt2_bake_near.comp" };

/* the bake's kernels' code into the key: each one's SPIR-V as built in, or
the kernels' folder's file of it where one is there (HALO_LT_SHADER_DIR's,
or a reload's: the replay's rt_reload, debug.agent_link's), so a bake made
by other code is never read back */
static void lt2_bake_kernels_hash(uint64_t hash[2], const char *const *kernels, size_t kernel_count)
{
	const char *folder = xgpu_vulkan_lt_shader_folder();
	size_t k;

	for (k = 0; k < kernel_count; k++)
	{
		const uint32_t *words;
		size_t count;
		FILE *file = NULL;

		if (folder && *folder)
		{
			char path[1100];

			snprintf(path, sizeof(path), "%s/%s.spv", folder, kernels[k]);
			file = fopen(path, "rb");
		}
		if (file)
		{
			unsigned char chunk[4096];
			size_t got;

			while ((got = fread(chunk, 1, sizeof(chunk), file)) > 0)
				lt2_bake_hash(hash, chunk, got);
			fclose(file);
		}
		else if (xgpu_vulkan_lt2_kernel_words(kernels[k], &words, &count) && words)
			lt2_bake_hash(hash, words, count * sizeof(uint32_t));
		lt2_bake_hash(hash, kernels[k], strlen(kernels[k]));
	}
}

static void lt2_bake_code(uint64_t hash[2])
{
	lt2_bake_kernels_hash(hash, lt2_bake_kernels, sizeof(lt2_bake_kernels) / sizeof(lt2_bake_kernels[0]));
}

static void lt2_bake_glow_code(uint64_t hash[2], int object_glows)
{
	static const char *const structure_kernels[] = { "lt2_glow_measure.comp", "lt2_bake_glow_draw.comp" };
	static const char *const object_kernels[] = { "lt2_bake_object_glow.comp", "lt2_bake_glow_draw.comp" };

	lt2_bake_kernels_hash(hash, object_glows ? object_kernels : structure_kernels, 2u);
}

/* the cache's folder, made (folders as mkdir -p); FALSE none */
static int lt2_bake_folder(char *folder, size_t size)
{
	const char *chosen = getenv("HALO_LT2_BAKE_CACHE");
	char *slash;

	if (chosen)
	{
		if (!*chosen)
			return 0;
		snprintf(folder, size, "%s", chosen);
	}
	else
	{
#ifdef _WIN32
		const char *local = getenv("LOCALAPPDATA");

		if (!local || !*local)
			return 0;
		snprintf(folder, size, "%s\\OpenH1\\lt2_bake", local);
#else
		const char *cache = getenv("XDG_CACHE_HOME"), *home = getenv("HOME");

		if (cache && *cache)
			snprintf(folder, size, "%s/openh1/lt2_bake", cache);
		else if (home && *home)
			snprintf(folder, size, "%s/.cache/openh1/lt2_bake", home);
		else
			return 0;
#endif
	}
	for (slash = folder + 1; *slash; slash++)
	{
		if (*slash == '/' || *slash == '\\')
		{
			char kept = *slash;

			*slash = 0;
			mkdir(folder, 0755);
			*slash = kept;
		}
	}
	return !mkdir(folder, 0755) || errno == EEXIST;
}

static int lt2_bake_path(char *path, size_t size)
{
	char folder[1024];

	if (!lt2_bake_folder(folder, sizeof(folder)))
		return 0;
	snprintf(path, size, "%s/%016llx%016llx.bin", folder, (unsigned long long)bake.key[0],
		(unsigned long long)bake.key[1]);
	return 1;
}

static float lt2_bake_half(uint16_t h)
{
	uint32_t sign = (uint32_t)(h & 0x8000u) << 16, exponent = (h >> 10) & 0x1Fu, mantissa = h & 0x3FFu, bits;
	float value;

	if (exponent == 0)
	{
		value = ldexpf((float)mantissa, -24);
		return sign ? -value : value;
	}
	if (exponent == 31)
		bits = sign | 0x7F800000u | (mantissa << 13);
	else
		bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
	memcpy(&value, &bits, sizeof(value));
	return value;
}

/* the key of the bake of this lattice with these lights: the bake's version and settings, the structure, the lamps and
suns, the kernels' code */
static void lt2_bake_key(void)
{
	uint32_t settings[3];

	lt2_bake_hash_start(bake.key);
	settings[0] = LT2_BAKE_VERSION;
	settings[1] = bake.samples;
	settings[2] = bake.count;
	lt2_bake_hash(bake.key, settings, sizeof(settings));
	lt2_bake_hash(bake.key, bake.geometry, sizeof(bake.geometry));
	lt2_bake_hash(bake.key, bake.lights, sizeof(bake.lights));
	lt2_bake_code(bake.key);
}

/* the pack image's rows for count texels (two pixels each) */
static uint32_t lt2_bake_pack_height(uint32_t count)
{
	return (2u * count + LT2_BAKE_PACK_WIDTH - 1u) / LT2_BAKE_PACK_WIDTH;
}

static void *lt2_bake_reader(void *unused)
{
	size_t got = fread(loader.words, 1, loader.bytes, loader.file);

	(void)unused;
	fclose(loader.file);
	pthread_mutex_lock(&loader.lock);
	loader.ok = got == loader.bytes;
	loader.done = 1;
	pthread_mutex_unlock(&loader.lock);
	return NULL;
}

/* the file of bake.key opened, its header and still set read (into
read_set), its texels' reading begun on a thread of its own: TRUE where
there is one of this key */
static int lt2_bake_open(void)
{
	struct lt2_bake_file_header header;
	FILE *file;
	uint32_t height;

	if (loader.running || !lt2_bake_path(loader.path, sizeof(loader.path)))
		return 0;
	file = fopen(loader.path, "rb");
	if (!file)
		return 0;
	height = lt2_bake_pack_height(bake.count);
	if (fread(&header, sizeof(header), 1, file) != 1 || memcmp(header.magic, LT2_BAKE_MAGIC, 8) ||
		header.version != LT2_BAKE_VERSION || header.texels != bake.count || header.triangles != bake.triangles ||
		header.key[0] != bake.key[0] || header.key[1] != bake.key[1] || header.still > LT2_BAKE_STILL_MOST ||
		fread(read_set, sizeof(read_set[0]), header.still, file) != header.still ||
		!(loader.words = calloc((size_t)LT2_BAKE_PACK_WIDTH * height, 16u)))
	{
		fclose(file);
		return 0;
	}
	read_set_count = header.still;
	loader.file = file;
	loader.bytes = (size_t)bake.count * 32u;
	loader.height = height;
	loader.done = loader.ok = 0;
	if (pthread_create(&loader.thread, NULL, lt2_bake_reader, NULL))
	{
		fclose(file);
		free(loader.words);
		loader.words = NULL;
		return 0;
	}
	loader.running = 1;
	return 1;
}

/* the reader's thread ended (waited for where wait), its words kept: 1
read, 0 not, -1 still reading */
static int lt2_bake_read_done(int wait)
{
	int done, ok;

	if (!loader.running)
		return 0;
	pthread_mutex_lock(&loader.lock);
	done = loader.done;
	ok = loader.ok;
	pthread_mutex_unlock(&loader.lock);
	if (!done && !wait)
		return -1;
	pthread_join(loader.thread, NULL);
	loader.running = 0;
	return ok || loader.ok;
}

/* a read under way let go of (a new lattice) */
static void lt2_bake_read_stop(void)
{
	if (loader.running)
		(void)lt2_bake_read_done(1);
	free(loader.words);
	loader.words = NULL;
	bake.loading = 0;
	if (bake.load_image)
	{
		xgpu_vulkan_lt2_image_free(bake.load_image);
		bake.load_image = NULL;
	}
}

/* the read words uploaded into the pack image (bake.load_image), for the
draw to unpack (in _begin: before the frame's dispatches) */
static int lt2_bake_upload(void)
{
	uint32_t row, rows = 128u, row_bytes = LT2_BAKE_PACK_WIDTH * 16u;

	bake.load_image = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_BAKE_PACK_WIDTH, loader.height);
	if (bake.load_image)
		for (row = 0; row < loader.height; row += rows)
		{
			uint32_t n = loader.height - row < rows ? loader.height - row : rows;

			xgpu_vulkan_image_upload(bake.load_image, 0, 0, 0, row, 0, LT2_BAKE_PACK_WIDTH, n, 1,
				(const unsigned char *)loader.words + (size_t)row * row_bytes, row_bytes, n * row_bytes);
		}
	free(loader.words);
	loader.words = NULL;
	return bake.load_image != NULL;
}

/* the scene's still set (the last xgpu_vulkan_rt_store_still's) into set */
static uint32_t lt2_bake_set_now(struct lt2_bake_file_still *set)
{
	static uint64_t signatures[LT2_BAKE_STILL_MOST];
	static float boxes[LT2_BAKE_STILL_MOST][2][3];
	int count = xgpu_vulkan_rt_store_still_entries(signatures, boxes, LT2_BAKE_STILL_MOST), index;

	for (index = 0; index < count; index++)
	{
		set[index].signature = signatures[index];
		memcpy(set[index].box, boxes[index], sizeof(boxes[index]));
	}
	return (uint32_t)count;
}

/* (the room within which a member of the scene's still set is the one of
the bake's whose box is that far apart at most: LT2_BAKE_SAME_BOX) */
#define LT2_BAKE_SAME_BOX (1.0f / 32.0f)

static int lt2_bake_still_order(const void *a, const void *b)
{
	uint64_t x = ((const struct lt2_bake_file_still *)a)->signature,
		y = ((const struct lt2_bake_file_still *)b)->signature;

	return x < y ? -1 : x > y;
}

/* the members of the scene's still set (sorted by signature) that are the
bake's own (file_set's) a float's width apart taken by its signatures: a
member the bake's set lacks, and one of the bake's the scene lacks, of the
same kind (a placed object's held or not, the signature's lowest bit) whose
boxes are the same to LT2_BAKE_SAME_BOX, well under a lightmap texel. A
signature hashes the transform's bits, and they are not the same from one
load to the next: b40's BSP 3's three stacked placed objects were held a
float's width apart at each load (their boxes the same to a thousandth), so
the set read from the file differed from the scene's by them (three come,
three held) at every load, a third of the BSP's texels baked again, and the
file's set grew by three held at each. The count taken */
static int lt2_bake_set_as_file(struct lt2_bake_file_still *now, uint32_t count)
{
	static uint32_t lone_now[LT2_BAKE_STILL_MOST], lone_file[LT2_BAKE_STILL_MOST];
	uint32_t a = 0, b = 0, nows = 0, files = 0, i, j;
	int taken = 0;

	if (file_set_made != bake.made)
		return 0;
	while (a < file_set_count || b < count)
	{
		if (b == count || (a < file_set_count && file_set[a].signature < now[b].signature))
			lone_file[files++] = a++;
		else if (a == file_set_count || now[b].signature < file_set[a].signature)
			lone_now[nows++] = b++;
		else
		{
			a++;
			b++;
		}
	}
	for (i = 0; i < nows; i++)
	{
		struct lt2_bake_file_still *one = &now[lone_now[i]];

		for (j = 0; j < files; j++)
		{
			const struct lt2_bake_file_still *theirs = lone_file[j] < file_set_count ? &file_set[lone_file[j]] : NULL;
			int corner, axis, near = theirs && !((theirs->signature ^ one->signature) & 1ull);

			for (corner = 0; near && corner < 2; corner++)
				for (axis = 0; axis < 3; axis++)
					near = near && fabsf(theirs->box[corner][axis] - one->box[corner][axis]) <= LT2_BAKE_SAME_BOX;
			if (!near)
				continue;
			one->signature = theirs->signature;
			memcpy(one->box, theirs->box, sizeof(one->box));
			/* (each of the bake's taken once) */
			lone_file[j] = file_set_count;
			taken++;
			break;
		}
	}
	if (taken)
		qsort(now, count, sizeof(now[0]), lt2_bake_still_order);
	return taken;
}

/* the scene's still set into set, with the placed objects the bake holds of
the same lattice that are not there now (lt2_bake_against's, kept across a
whole bake made again: a placed object is judged once a lattice, its going
no bake to make, so a10's taken away as its play begins are not missed at
its next load) */
static uint32_t lt2_bake_set_held(struct lt2_bake_file_still *set)
{
	static struct lt2_bake_file_still now[LT2_BAKE_STILL_MOST];
	uint32_t count = lt2_bake_set_now(now), a = 0, b = 0, made = 0;

	if (file_set_made != bake.made)
		file_set_count = 0;
	(void)lt2_bake_set_as_file(now, count);
	while ((a < file_set_count || b < count) && made < LT2_BAKE_STILL_MOST)
	{
		if (b == count || (a < file_set_count && file_set[a].signature < now[b].signature))
		{
			if (file_set[a].signature & 1ull)
				set[made++] = file_set[a];
			a++;
		}
		else
		{
			if (a < file_set_count && now[b].signature == file_set[a].signature)
				a++;
			set[made++] = now[b++];
		}
	}
	return made;
}

/* what of the still set differs from what the bake shown holds (file_set:
a whole bake's at its start, a file's, and the changes since), both sorted
by signature, baked again in its boxes (bake_changed's), and file_set made
the scene's: what came, and what went but a placed object's
(xgpu_vulkan_rt.c's signature's lowest bit), which the bake keeps while
it is not there, as rt_held keeps one that moved: a script's placed
objects made some ticks after the loading screen let go (a10's at tick
3), or taken away, are no bake to make again. The boxes' count; *held
the placed ones kept */
static int lt2_bake_against(int *held, int *came)
{
	static struct lt2_bake_file_still now[LT2_BAKE_STILL_MOST], kept[LT2_BAKE_STILL_MOST];
	static float boxes[LT2_BAKE_BOXES + 1][2][3];
	uint32_t count = lt2_bake_set_now(now), a = 0, b = 0, made = 0;
	int found = 0, keeping = 0, coming = 0, taken = lt2_bake_set_as_file(now, count);
	static int taken_said;

	while (a < file_set_count || b < count)
	{
		const struct lt2_bake_file_still *one;

		if (b == count || (a < file_set_count && file_set[a].signature < now[b].signature))
		{
			one = &file_set[a++];
			/* (a placed object's, not there now: kept) */
			if (one->signature & 1ull)
			{
				if (made < LT2_BAKE_STILL_MOST)
					kept[made++] = *one;
				keeping++;
				continue;
			}
		}
		else if (a == file_set_count || now[b].signature < file_set[a].signature)
		{
			one = &now[b++];
			if (made < LT2_BAKE_STILL_MOST)
				kept[made++] = *one;
			coming++;
		}
		else
		{
			if (made < LT2_BAKE_STILL_MOST)
				kept[made++] = now[b];
			a++;
			b++;
			continue;
		}
		if (found <= LT2_BAKE_BOXES)
			memcpy(boxes[found], one->box, sizeof(one->box));
		found++;
	}
	if (taken && taken_said < 8)
	{
		taken_said++;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %d of the still set the bake's own, their boxes within %g of its",
			taken, (double)LT2_BAKE_SAME_BOX);
	}
	memcpy(file_set, kept, sizeof(kept[0]) * made);
	file_set_count = made;
	file_set_made = bake.made;
	if (held)
		*held = keeping;
	if (came)
		*came = coming;
	if (found)
		xgpu_vulkan_lt2_bake_changed((const float (*)[2][3])boxes, found <= LT2_BAKE_BOXES ? found :
			LT2_BAKE_BOXES + 1);
	return found;
}

/* the still set compared with the bake's own once steady (lt2_bake_against),
said where it differs */
static void lt2_bake_differ(void)
{
	uint32_t had = file_set_count;
	int held = 0, came = 0, found = lt2_bake_against(&held, &came);

	bake.differ = 0;
	if (!found)
	{
		if (held)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still set as the bake's, %d placed objects of it not "
				"there yet held", held);
		return;
	}
	host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %d of the still set differ%s from the bake's %u (%d come, %d gone; "
		"%d placed objects of it not there held): baked again there", found, found == 1 ? "s" : "", had, came,
		found - came, held);
}

/* ---------- dispatching */

static int lt2_bake_run(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t first, uint32_t count,
	uint32_t flags, uint32_t extra, int written)
{
	uint32_t own[4], groups[3], blocks = (count + 63u) / 64u;

	if (!count)
		return 1;
	own[0] = first;
	own[1] = count;
	own[2] = flags;
	own[3] = extra;
	groups[0] = blocks < LT2_BAKE_ROW_GROUPS ? blocks : LT2_BAKE_ROW_GROUPS;
	groups[1] = (blocks + LT2_BAKE_ROW_GROUPS - 1u) / LT2_BAKE_ROW_GROUPS;
	groups[2] = 1;
	return xgpu_vulkan_lt2_dispatch(frame, kernel, groups, own, sizeof(own), &written, 1);
}

/* the bake's work over its texels (a run of them, or the list's) */
static int lt2_bake_all(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t flags)
{
	return lt2_bake_run(frame, kernel, 0u, bake.list_mode ? bake.list_count : bake.count,
		flags | (bake.list_mode ? LT2_BAKE_FROM_LIST : 0u), 0u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL));
}

/* the bake's work over every texel, whatever its list (extra: own.work's w) */
static int lt2_bake_every(struct xgpu_vulkan_lt2_frame *frame, const char *kernel, uint32_t flags, uint32_t extra)
{
	return lt2_bake_run(frame, kernel, 0u, bake.count, flags, extra, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL));
}

/* ---------- the bake's steps */

/* a bake to start at the frame's draw (all the texels, or the list's).
Where the texels hold a bake to show, it starts from their means as one
sample each (LT2_BAKE_SEED), which the still image goes on showing (the
whole bake's preview, the list's texels as they were): never a dark frame
for a bake; else from nothing, its first pass made in its first frame */
static void lt2_bake_start(int list_mode)
{
	bake.state = LT2_BAKE_STARTING;
	bake.list_mode = list_mode;
	bake.pass = bake.next = 0;
	bake.frozen = 0;
	bake.end_step = 0;
	bake.save_pending = 0;
	/* (with a bake shown held apart, from nothing: what the texels held is
	not shown, and the bake is the same whatever came before it) */
	bake.seed = bake.shown && !bake.shown_held;
	bake.said_baking = 0;
	/* (a whole bake: the still set it begins with, what its file keeps and
	what the scene's is compared with once steady, lt2_bake_differ) */
	if (!list_mode)
	{
		baked_set_count = lt2_bake_set_held(baked_set);
		memcpy(file_set, baked_set, sizeof(baked_set[0]) * baked_set_count);
		file_set_count = baked_set_count;
		file_set_made = bake.made;
		bake.differ = 1;
	}
}

/* its texels emptied, or seeded (a dispatch: the draw's) */
static void lt2_bake_empty(struct xgpu_vulkan_lt2_frame *frame)
{
	if (bake.list_mode || bake.seed)
	{
		if (!lt2_bake_all(frame, "lt2_bake_clear.comp", bake.seed ? LT2_BAKE_SEED : 0u))
			return;
	}
	else
		xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_STILL, 0u, bake.count * LT2_BAKE_TEXEL_BYTES, 0u);
	/* (the audit's halves emptied for a whole bake) */
	if (bake.audit_at && !bake.list_mode)
	{
		struct timespec now;

		xgpu_vulkan_lt2_fill(frame, LT2_BUFFER_OWN_STILL, bake.audit_at * 4u, bake.count * 16u, 0u);
		clock_gettime(CLOCK_MONOTONIC, &now);
		bake.audit_begun = (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
	}
	bake.seed = 0;
	bake.state = LT2_BAKE_BAKING;
}

/* a whole bake begun with the lights as they are (a new lattice's at its
first frame, or again: other lights): its key, its file read beside it
where there is one (the bake shown till it is) */
static void lt2_bake_full(void)
{
	lt2_bake_key();
	lt2_bake_read_stop();
	if (lt2_bake_open())
		bake.loading = 1;
	bake.boxes_count = bake.boxes_all = 0;
	lt2_bake_start(0);
}

/* a whole bake made again for what changed since the bake shown
(lt2_bake_boxes): its key the lights it bakes, and its file read where
that key is not the bake shown's (lights first seen in play: d20's BSP 3's
that a script takes away). Under the bake shown's own key the file is
that bake, or one whose still set differs from the scene's, which is what
asked for this bake: read again, it was shown in place of it and differed
again, a whole bake asked for and the file read at each frame (b40's BSP
3 at its second load, its set 3 placed objects apart, the boxes over a
third of its texels: 500 times a run, the bake in flux). It is made, and
written under that key with its own set (baked_set), which the next load
reads and agrees with */
static void lt2_bake_again(void)
{
	uint64_t shown[2];

	memcpy(shown, bake.key, sizeof(shown));
	lt2_bake_key();
	if (memcmp(shown, bake.key, sizeof(shown)))
	{
		lt2_bake_full();
		return;
	}
	lt2_bake_read_stop();
	bake.boxes_count = bake.boxes_all = 0;
	lt2_bake_start(0);
}

/* a list bake of the boxes kept (or a whole one); its list written (in
_begin: before any of the frame's dispatches names the buffer) */
static void lt2_bake_boxes(void)
{
	uint32_t *list;
	uint32_t found;

	if (!bake.boxes_count && !bake.boxes_all)
		return;
	/* (a whole bake again, as a new lattice's: its key the lights it bakes,
	its file read where there is one. It was the key of the lights the bake
	began with, so a set changed in play wrote its bake under the load's
	key, and the next load read it as the load's; and a change that comes
	at each play (d20's BSP 3's lights a script takes away as its play
	begins) is now read from its file the next time, not baked again) */
	if (bake.boxes_all)
	{
		bake.boxes_all = bake.boxes_count = 0;
		lt2_bake_again();
		return;
	}
	list = malloc(sizeof(uint32_t) * bake.count);
	found = list ? xgpu_vulkan_rt_store_texels_in((const float (*)[2][3])bake.boxes, bake.boxes_count, list,
		bake.count) : bake.count + 1u;
	bake.boxes_count = 0;
	/* (more than a third of the texels: the whole bake again, cheaper than
	a list and as good) */
	if (found > bake.count / 3u)
	{
		free(list);
		lt2_bake_again();
		return;
	}
	if (found)
	{
		xgpu_vulkan_buffer_write(bake.list, 0, list, found * (uint32_t)sizeof(uint32_t), 0);
		bake.list_count = found;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels in the changed boxes baked again", found);
		lt2_bake_start(1);
	}
	free(list);
}

/* the file written: whole under another name, then renamed (a process
killed while it writes leaves no file); TRUE written */
static int lt2_bake_write(const char *path, const struct lt2_bake_file_header *header,
	const struct lt2_bake_file_still *set, const void *texels)
{
	char temporary[1300];
	FILE *file;
	int saved = 0;

	snprintf(temporary, sizeof(temporary), "%s.tmp", path);
	file = fopen(temporary, "wb");
	if (!file)
		return 0;
	{
		int written = fwrite(header, sizeof(*header), 1, file) == 1 &&
			fwrite(set, sizeof(set[0]), header->still, file) == header->still &&
			fwrite(texels, 32u, header->texels, file) == header->texels;

		if (!fclose(file) && written)
		{
			remove(path);
			saved = !rename(temporary, path);
		}
	}
	if (!saved)
		remove(temporary);
	return saved;
}

static void lt2_bake_said_written(int saved, uint32_t texels, const char *path)
{
	if (saved)
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels written to %s", texels, path);
	else
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: not written to %s", path);
}

static void *lt2_bake_writer(void *argument)
{
	struct lt2_bake_saving *saving = argument;
	const void *texels = xgpu_vulkan_readback_wait(saving->readback);

	if (texels)
		lt2_bake_said_written(lt2_bake_write(saving->path, &saving->header, saving->set, texels),
			saving->header.texels, saving->path);
	xgpu_vulkan_readback_release(saving->readback);
	free(saving->set);
	free(saving);
	pthread_mutex_lock(&saver.lock);
	saver.done = 1;
	pthread_mutex_unlock(&saver.lock);
	return NULL;
}

/* the writer's thread ended (TRUE: none under way) */
static int lt2_bake_writer_free(void)
{
	int done;

	if (!saver.running)
		return 1;
	pthread_mutex_lock(&saver.lock);
	done = saver.done;
	pthread_mutex_unlock(&saver.lock);
	if (!done)
		return 0;
	pthread_join(saver.thread, NULL);
	saver.running = 0;
	return 1;
}

/* the whole bake packed and read back without waiting for the GPU, then
written to its file on a thread of its own (or, where no readback can be
had, read back waiting for the GPU and written now) */
/* the bake audit (HALO_LT2_AUDIT, tools/lt2_audit.py): a whole bake's
summary written into the folder, beside the structure's mesh and the
lamps (xgpu_vulkan_rt_store_dump) and its numbers: bsp-<n>.audit, its
"LT2AUD01", texels and triangles, then each texel's two words' quads of
lt/lt2_bake_audit.comp; bsp-<n>-<triangles>.bin; bsp-<n>.json. The game
is the same with it unset; set, the bake keeps its halves and the frame
the summary is made in waits for it (a debug run's) */
static void lt2_bake_audit_dump(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_image *pack;
	uint32_t *words = NULL, header[4], height = lt2_bake_pack_height(bake.count);
	char path[700];
	struct timespec now;
	double seconds;
	FILE *file;

	bake.audit_pending = 0;
	pack = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_BAKE_PACK_WIDTH, height);
	if (!pack)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, pack);
	if (lt2_bake_run(frame, "lt2_bake_audit.comp", 0u, bake.count, bake.audit_at, LT2_BAKE_PACK_WIDTH,
		LT2_IMAGE_OWN_STILL) && xgpu_vulkan_read_words(pack, 0, &words) > 0 && words)
	{
		snprintf(path, sizeof(path), "%s/bsp-%d.audit", bake.audit_dir, bake.audit_count);
		file = fopen(path, "wb");
		if (file)
		{
			memcpy(header, "LT2AUD01", 8);
			header[2] = bake.count;
			header[3] = bake.triangles;
			fwrite(header, 4, 4, file);
			fwrite(words, 32, bake.count, file);
			fclose(file);
		}
		snprintf(path, sizeof(path), "%s/bsp-%d", bake.audit_dir, bake.audit_count);
		(void)xgpu_vulkan_rt_store_dump(path, lamp_words, bake.lamp_used);
		clock_gettime(CLOCK_MONOTONIC, &now);
		seconds = (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
		snprintf(path, sizeof(path), "%s/bsp-%d.json", bake.audit_dir, bake.audit_count);
		file = fopen(path, "w");
		if (file)
		{
			fprintf(file, "{\"mesh\": %u, \"triangles\": %u, \"texels\": %u, \"samples\": %u, \"geometry\": "
				"\"%016llx\", \"lamps\": %u, \"emitters\": %u, \"self_lit\": %u, \"still_lights\": %u, "
				"\"suns_and_sky\": %u, \"glows\": %d, \"ms_per_million\": %.4f, \"gpu_seconds\": %.3f, "
				"\"seconds_lattice_to_whole\": %.2f, \"seconds_bake\": %.2f, \"texels_buffer_bytes\": %llu, "
				"\"lamps_buffer_bytes\": %llu, \"lattice_room\": %u, \"near_room\": %u}\n", bake.mesh,
				bake.triangles, bake.count, bake.samples, (unsigned long long)bake.geometry[0], bake.lamp_count,
				bake.parts[0], bake.parts[2], bake.parts[3], bake.parts[4], bake.glow_count, bake.ms_per_million,
				bake.ms_per_million * (double)bake.count * (double)bake.samples * 1.0e-9, seconds - bake.audit_lattice,
				seconds - bake.audit_begun, (unsigned long long)(bake.room + lt2_bake_alpha_texels(bake.room)) *
				LT2_BAKE_TEXEL_BYTES + (unsigned long long)bake.room * 16u, (unsigned long long)(LT2_BAKE_LAMP_WORDS +
				bake.near_room * LT2_BAKE_NEAR) * 4u, bake.room, bake.near_room);
			fclose(file);
		}
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: audit %d written (%u texels, %u triangles)", bake.audit_count,
			bake.count, bake.triangles);
		bake.audit_count++;
	}
	free(words);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, NULL);
	xgpu_vulkan_lt2_image_free(pack);
}

static void lt2_bake_save(struct xgpu_vulkan_lt2_frame *frame)
{
	struct xgpu_vulkan_image *pack;
	struct lt2_bake_saving *saving;
	char path[1200];
	int format;

	/* (one file at a time: the next frame's, once the last is written) */
	if (!lt2_bake_writer_free())
		return;
	bake.save_pending = 0;
	if (!lt2_bake_path(path, sizeof(path)))
		return;
	saving = calloc(1, sizeof(*saving));
	if (saving)
		saving->set = malloc(sizeof(baked_set[0]) * (baked_set_count ? baked_set_count : 1u));
	pack = xgpu_vulkan_lt2_image(NULL, XGPU_VULKAN_FORMAT_RGBA32_UINT, LT2_BAKE_PACK_WIDTH,
		lt2_bake_pack_height(bake.count));
	if (!saving || !saving->set || !pack)
		goto failed;
	memcpy(saving->header.magic, LT2_BAKE_MAGIC, 8);
	saving->header.version = LT2_BAKE_VERSION;
	saving->header.texels = bake.count;
	saving->header.triangles = bake.triangles;
	saving->header.samples = bake.samples;
	saving->header.key[0] = bake.key[0];
	saving->header.key[1] = bake.key[1];
	saving->header.still = baked_set_count;
	memcpy(saving->set, baked_set, sizeof(baked_set[0]) * baked_set_count);
	snprintf(saving->path, sizeof(saving->path), "%s", path);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, pack);
	if (!lt2_bake_run(frame, "lt2_bake_pack.comp", 0u, bake.count, 0u, LT2_BAKE_PACK_WIDTH, LT2_IMAGE_OWN_STILL))
		goto failed;
	saving->readback = xgpu_vulkan_readback_begin(pack, 0, &format);
	if (saving->readback)
	{
		saver.done = 0;
		if (!pthread_create(&saver.thread, NULL, lt2_bake_writer, saving))
		{
			saver.running = 1;
			saving = NULL;
		}
		else
		{
			xgpu_vulkan_readback_release(saving->readback);
			saving->readback = NULL;
		}
	}
	if (saving)
	{
		uint32_t *words = NULL;

		if (xgpu_vulkan_read_words(pack, 0, &words) > 0 && words)
			lt2_bake_said_written(lt2_bake_write(path, &saving->header, saving->set, words), bake.count, path);
		else
			lt2_bake_said_written(0, bake.count, path);
		free(words);
	}
failed:
	if (saving)
	{
		free(saving->set);
		free(saving);
	}
	if (pack)
	{
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, NULL);
		xgpu_vulkan_lt2_image_free(pack);
	}
}

/* the bake's timestamps' pool and functions, once (FALSE: no timing: the
slice its least budget's at a guessed rate) */
static int lt2_bake_timing(void)
{
	struct xgpu_vulkan_fsr_device device;
	PFN_vkCreateQueryPool create;
	VkQueryPoolCreateInfo info;

	if (bake.queries || bake.timing_tried)
		return bake.queries != VK_NULL_HANDLE;
	bake.timing_tried = 1;
	if (!(xgpu_vulkan_rt_timestamp_period() > 0.0f))
		return 0;
	xgpu_vulkan_lt2_device(&device);
	bake.device = device.device;
	create = (PFN_vkCreateQueryPool)device.get_device_proc_addr(device.device, "vkCreateQueryPool");
	bake.write_timestamp = (PFN_vkCmdWriteTimestamp)device.get_device_proc_addr(device.device, "vkCmdWriteTimestamp");
	bake.reset_queries = (PFN_vkCmdResetQueryPool)device.get_device_proc_addr(device.device, "vkCmdResetQueryPool");
	bake.query_results = (PFN_vkGetQueryPoolResults)device.get_device_proc_addr(device.device,
		"vkGetQueryPoolResults");
	if (!create || !bake.write_timestamp || !bake.reset_queries || !bake.query_results)
		return 0;
	memset(&info, 0, sizeof(info));
	info.sType = VK_STRUCTURE_TYPE_QUERY_POOL_CREATE_INFO;
	info.queryType = VK_QUERY_TYPE_TIMESTAMP;
	info.queryCount = 2u * LT2_BAKE_TIMED;
	if (create(bake.device, &info, NULL, &bake.queries) != VK_SUCCESS)
		bake.queries = VK_NULL_HANDLE;
	return bake.queries != VK_NULL_HANDLE;
}

/* a timestamp of the slot's (0 its first, 1 its last), outside the passes,
in the stream's order (the first resets the pair) */
static void lt2_bake_stamp(int slot, int last)
{
	VkCommandBuffer commands;

	xgpu_vulkan_outside_kernel("lt2 bake time");
	commands = xgpu_vulkan_outside_begin(NULL, 0, NULL, 0);
	if (!last)
		bake.reset_queries(commands, bake.queries, (uint32_t)(2 * slot), 2);
	bake.write_timestamp(commands, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, bake.queries, (uint32_t)(2 * slot + last));
	xgpu_vulkan_outside_end(commands);
	xgpu_vulkan_outside_kernel(NULL);
}

/* the slots the GPU is past read: each one's milliseconds a million samples,
the measure kept as a mean that follows the last few */
static void lt2_bake_timing_read(void)
{
	uint64_t completed = xgpu_vulkan_completed();
	int slot;

	for (slot = 0; slot < LT2_BAKE_TIMED; slot++)
	{
		uint64_t stamps[2];
		double ms;

		if (!bake.timed_serial[slot] || bake.timed_serial[slot] > completed)
			continue;
		if (bake.query_results(bake.device, bake.queries, (uint32_t)(2 * slot), 2, sizeof(stamps), stamps,
			sizeof(stamps[0]), VK_QUERY_RESULT_64_BIT) == VK_SUCCESS && stamps[1] > stamps[0] &&
			bake.timed_samples[slot])
		{
			ms = (double)(stamps[1] - stamps[0]) * (double)xgpu_vulkan_rt_timestamp_period() * 1.0e-6;
			ms = ms * 1.0e6 / (double)bake.timed_samples[slot];
			bake.ms_per_million = bake.ms_per_million > 0.0 ? 0.7 * bake.ms_per_million + 0.3 * ms : ms;
		}
		bake.timed_serial[slot] = 0;
	}
}

/* whether a round ends at pass pass: the samples' eightieth, then each
round twice the last (8, 24, 56 and 120 of 640): the first bounce in a few
passes, the last round the most samples */
static int lt2_bake_round_end(uint32_t pass)
{
	uint32_t first = bake.samples / 80u ? bake.samples / 80u : 1u, k;

	for (k = 1; k <= 4; k++)
		if (pass == first * ((1u << k) - 1u) && pass < bake.samples)
			return 1;
	return 0;
}

static int lt2_bake_lights_bound(const struct xgpu_vulkan_lt2_frame *frame)
{
	const uint32_t *row = frame->common->lane[LT2_LANE_LIGHTS];

	return frame->lights || !(row[0] || row[1] || row[2]);
}

/* each structure triangle's near lamps made for the lamps and the lattice
as they are, where they are not yet (lt/lt2_bake_near.comp), before any
pass samples with them: FALSE not made (no pass this frame) */
static int lt2_bake_near(struct xgpu_vulkan_lt2_frame *frame)
{
	if (!lt2_bake_lights_bound(frame))
		return 0;
	if (bake.near_made == bake.near_wanted)
		return 1;
	/* Live wavefront PT allocates bake.lamps without the per-triangle
	LT2_BAKE_NEAR tail; grow on demand if Photo / Reference / megakernel
	mode ever requests per-triangle near lists. */
	if (bake.near_room < bake.triangles)
	{
		uint32_t room = bake.triangles + bake.triangles / 4u;
		uint32_t bytes = (LT2_BAKE_LAMP_WORDS + room * LT2_BAKE_NEAR) * (uint32_t)sizeof(uint32_t);
		struct xgpu_vulkan_buffer *lamps;

		if (!bake.lamps || !bake.lamps_bytes)
			return 0;
		xgpu_vulkan_buffer_async_hint(1);
		lamps = xgpu_vulkan_lt2_buffer(bytes);
		xgpu_vulkan_buffer_async_hint(0);
		if (!lamps)
			return 0;
		if (!xgpu_vulkan_lt2_copy(frame, bake.lamps, lamps, bake.lamps_bytes))
		{
			xgpu_vulkan_lt2_buffer_free(lamps);
			return 0;
		}
		xgpu_vulkan_lt2_buffer_free(bake.lamps);
		xgpu_vulkan_lt2_buffer_free(bake.lamps_shown);
		bake.lamps = lamps;
		bake.lamps_shown = NULL;
		bake.lamps_bytes = bytes;
		bake.shown_held = 0;
		bake.near_room = room;
		xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, bake.lamps);
	}
	if (!lt2_bake_run(frame, "lt2_bake_near.comp", 0u, bake.triangles, 0u, 0u,
		LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL + 1)))
		return 0;
	bake.near_made = bake.near_wanted;
	return 1;
}

/* this frame's slice of the bake: passes of one sample a texel, the
rounds' freezes at their starts, the smoothing at the end */
static void lt2_bake_slice(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t work = bake.list_mode ? bake.list_count : bake.count;
	uint32_t budget, done = 0;
	int dispatches = 0, timed = lt2_bake_timing(), slot = bake.timed_slot;
	uint64_t nanoseconds;
	int measured;

	if (!lt2_bake_near(frame))
		return;
	/* (the slice from the GPU time it may take: its least budget, more
	where the frame (the backend's GPU time a frame, less the bake's own)
	leaves room under the frame's time; at the measured rate, the first
	slices at a guessed one) */
	if (timed)
		lt2_bake_timing_read();
	nanoseconds = xgpu_vulkan_gpu_nanoseconds(&measured);
	if (measured && bake.gpu_nanoseconds && nanoseconds > bake.gpu_nanoseconds)
		bake.frame_gpu_ms = (double)(nanoseconds - bake.gpu_nanoseconds) * 1.0e-6;
	bake.gpu_nanoseconds = measured ? nanoseconds : 0;
	if (bake.by_work)
		bake.slice = xgpu_vulkan_lt2_bake_holding() ? (float)LT2_BAKE_HOLD_SLICE_MOST : (float)bake.slice_most;
	else if (bake.ms_per_million > 0.0)
	{
		double own = bake.ms_per_million * bake.slice * 1.0e-6, room = bake.budget_ms;

		/* (the loading screen holding for it: its frames unseen, the
		bake takes the hold's time) */
		if (xgpu_vulkan_lt2_bake_holding())
			room = bake.hold_ms;
		else if (bake.frame_gpu_ms > 0.0)
		{
			double rest = bake.frame_gpu_ms - own, spare = (double)bake.frame_ms - rest;

			room = spare > room ? spare : room;
			room = room > LT2_BAKE_BUDGET_MOST_MS ? LT2_BAKE_BUDGET_MOST_MS : room;
		}
		bake.slice = (float)(room / bake.ms_per_million * 1.0e6);
	}
	/* (the most a frame: more while the loading screen holds, where a fast
	GPU's slice of the hold's time is past a played frame's most) */
	{
		float most = xgpu_vulkan_lt2_bake_holding() ? (float)LT2_BAKE_HOLD_SLICE_MOST : (float)bake.slice_most;

		bake.slice = bake.slice < (float)bake.slice_least ? (float)bake.slice_least : bake.slice > most ? most :
			bake.slice;
	}
	budget = (uint32_t)bake.slice;
	/* (a whole bake from nothing, nothing shown: its first pass in its first
	frame, whatever it costs, so the still image has every texel at once:
	once, at a level's or BSP's first frames, never a dark one) */
	if (!bake.shown && !bake.list_mode && bake.pass == 0)
		budget = work > budget ? work : budget;
	if (timed && !bake.timed_serial[slot])
		lt2_bake_stamp(slot, 0);
	else
		timed = 0;
	if (!bake.said_baking)
	{
		bake.said_baking = 1;
		host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels%s, %u samples each, %u lamps, %u suns", work,
			bake.list_mode ? " (changed)" : "", bake.samples, bake.lamp_count, lamp_words[1]);
	}
	while (budget && bake.state == LT2_BAKE_BAKING && dispatches++ < LT2_BAKE_DISPATCHES)
	{
		uint32_t n;

		if (!bake.next)
		{
			if (bake.pass == bake.samples)
			{
				/* (the gather's means copied, then smoothed from the copy,
				then stitched, then the whole light frozen from it for a
				later bake of boxes to read: each step once, the next frame
				on from the one not done) */
				if (bake.end_step == 0 && lt2_bake_all(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP | LT2_BAKE_GATHER))
					bake.end_step = 1;
				if (bake.end_step == 1 && lt2_bake_all(frame, "lt2_bake_smooth.comp", 0u))
					bake.end_step = 2;
				/* (then each layer stitched across the triangles' edges, its
				means copied into layer 5 and stitched from the copy, over
				every texel: a list's edges' neighbours are outside it; and
				the whole light frozen again over every texel, layer 5 having
				held the copies) */
				while (bake.end_step >= 2 && bake.end_step < 2 + 2 * LT2_BAKE_STITCH_LAYERS &&
					lt2_bake_every(frame, "lt2_bake_stitch.comp", 0u, (uint32_t)(bake.end_step - 2) / 2u |
						((bake.end_step - 2) % 2 ? LT2_BAKE_STITCH_JOIN : 0u)))
					bake.end_step++;
				if (bake.end_step == 2 + 2 * LT2_BAKE_STITCH_LAYERS &&
					lt2_bake_every(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP, 0u))
					bake.end_step++;
				if (bake.end_step != 3 + 2 * LT2_BAKE_STITCH_LAYERS)
					break;
				bake.state = LT2_BAKE_WHOLE;
				bake.serial++;
				bake.save_pending = !bake.list_mode;
				bake.audit_pending = bake.audit_at && !bake.list_mode;
				bake.ready = 1;
				bake.list_mode = 0;
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: whole (%u texels, %u samples each, %u lamps; %.3f ms of "
					"GPU time a million texel samples, about %.1f s in all)", work, bake.samples, bake.lamp_count,
					bake.ms_per_million, bake.ms_per_million * (double)work * (double)bake.samples * 1.0e-9);
				break;
			}
			/* (the rounds: four freezes, each round twice the last, each
			round's gather one bounce over the last's whole light; the
			first's reads none) */
			if (bake.pass && bake.frozen != bake.pass && lt2_bake_round_end(bake.pass))
			{
				if (!lt2_bake_all(frame, "lt2_bake_freeze.comp", 0u))
					break;
				bake.frozen = bake.pass;
			}
		}
		n = work - bake.next < budget ? work - bake.next : budget;
		if (!lt2_bake_run(frame, "lt2_bake.comp", bake.next, n, bake.list_mode ? LT2_BAKE_FROM_LIST : 0u,
			bake.list_mode ? 0u : bake.audit_at,
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
			break;
		budget -= n;
		done += n;
		bake.next += n;
		if (bake.next == work)
		{
			bake.next = 0;
			bake.pass++;
			if (!bake.list_mode)
				bake.shown = 1;
		}
	}
	if (timed)
	{
		lt2_bake_stamp(slot, 1);
		bake.timed_serial[slot] = xgpu_vulkan_serial();
		bake.timed_samples[slot] = done;
		bake.timed_slot = (slot + 1) % LT2_BAKE_TIMED;
	}
}

/* ---------- the lane's entries */

/* whether every input a whole bake reads is whole, so that it begins once,
not begun again a frame or two in as the rest come (each restart the bake's
work thrown away, and its file looked for under a key that is not the
level's): the light list's, from the level as it starts (its first tick
run, xgpu_vulkan_lt_level_started: a campaign level's scripts' start places
and turns on lights, a50's one still light, which its first picture's list
lacked: 68 lamps, then 69 a frame later, begun again); and lane D's still
set, none of its still lights waiting for its gel's texture to come into
the scene (xgpu_vulkan_lt2_lights_still_whole). The one place a bake's
inputs are waited for: another input that comes a few frames after the
lattice (the objects' glows' measure) joins here. (Not the lightmap pages
the still image's anchor reads, which the bake does not: lt2_still.comp
reads them as it draws.) Waited for at most LT2_BAKE_INPUTS_SECONDS of the
lattice's frames */
static int lt2_bake_inputs_whole(void)
{
	int started = xgpu_vulkan_lt_level_started();
	int whole = started && xgpu_vulkan_lt2_lights_still_whole();
	float limit = started ? lt2_bake_wait_limit(LT2_BAKE_INPUTS_SECONDS) : LT2_BAKE_INPUTS_SECONDS;

	if (whole || bake.waited < limit)
		return whole;
	if (!bake.inputs_said)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: its inputs not whole after %.2f s of the lattice's frames (%s): "
			"begun without them", (double)limit, !started ?
			"the level's first tick not run" : "a still light's gel not in the scene");
		bake.inputs_said = 1;
	}
	return 1;
}

/* The per-texel irradiance buffers belong to hybrid lighting and bake diagnostics. */
static int lt2_bake_texel_buffers(uint32_t texels)
{
	struct xgpu_vulkan_buffer *working, *indices, *shown;
	uint32_t room, bytes, audit_at;

	if (bake.room >= texels && bake.texels && bake.list && bake.texels_shown)
		return 1;
	/* Release a smaller lattice before growing; both sets need not fit
	in VRAM at once. Invalidate the solve even if only part of the next
	allocation succeeds and a later frame comes back to this BSP. */
	xgpu_vulkan_lt2_buffer_free(bake.texels);
	xgpu_vulkan_lt2_buffer_free(bake.list);
	xgpu_vulkan_lt2_buffer_free(bake.texels_shown);
	bake.texels = bake.list = bake.texels_shown = NULL;
	bake.shown_held = bake.shown = bake.ready = 0;
	bake.room = 0;
	bake.state = LT2_BAKE_NONE;
	room = texels + texels / 4u;
	room = room < bake.texels_most ? room : bake.texels_most;
	room = room > texels ? room : texels;
	bytes = (room + lt2_bake_alpha_texels(room)) * LT2_BAKE_TEXEL_BYTES;
	/* The optional audit starts after the alpha scratch and uses four words per texel. */
	audit_at = bake.audit_dir[0] ? bytes / sizeof(uint32_t) : 0u;
	working = xgpu_vulkan_lt2_buffer(bytes + (audit_at ? room * 16u : 0u));
	indices = working ? xgpu_vulkan_lt2_buffer(room * (uint32_t)sizeof(uint32_t)) : NULL;
	shown = indices ? xgpu_vulkan_lt2_buffer(bytes) : NULL;
	if (!shown)
	{
		xgpu_vulkan_lt2_buffer_free(indices);
		xgpu_vulkan_lt2_buffer_free(working);
		return 0;
	}
	bake.texels = working;
	bake.list = indices;
	bake.texels_shown = shown;
	bake.room = room;
	bake.texels_bytes = bytes;
	bake.audit_at = audit_at;
	return 1;
}

static uint64_t lt2_bake_now(void);

static void lt2_bake_sources_settle(void)
{
	if (!bake.sources_only || !xgpu_vulkan_pt_wavefront() || !bake.present)
		return;
	if (!bake.glows_measured || !bake.lamps_uploaded || !bake.inputs)
		return;
	if (bake.state != LT2_BAKE_WHOLE)
	{
		bake.state = LT2_BAKE_WHOLE;
		bake.ready = 1;
	}
	if (!bake.sources_settled_logged)
	{
		double elapsed_ms = bake.audit_lattice > 0.0 ?
			((double)lt2_bake_now() * 1.0e-9 - bake.audit_lattice) * 1000.0 : 0.0;

		if (elapsed_ms < 0.0)
			elapsed_ms = 0.0;
		host_logf(HOST_LOG_INFO, "vulkan: source-lit PT: emitters ready in %.1f ms (%u lamps, %s)",
			elapsed_ms, bake.lamp_count, bake.sources_how ? bake.sources_how : "measured");
		bake.sources_settled_logged = 1;
	}
}

/* Stop an in-flight solve before publishing live sources. Hybrid will load
or solve the current scene when requested again. Keep the measured glow
geometry and rebuild the lamp list with the new mode's source powers. */
static void lt2_bake_mode(int sources_only)
{
	if (bake.sources_only == sources_only)
		return;
	bake.sources_only = sources_only;
	bake.inputs = 0;
	lt2_bake_read_stop();
	bake.state = bake.made ? LT2_BAKE_WAITING : LT2_BAKE_NONE;
	bake.ready = bake.shown = bake.shown_held = bake.seed = bake.differ = 0;
	bake.sources_how = NULL;
	bake.sources_settled_logged = 0;
	bake.list_mode = bake.refreeze = bake.save_pending = bake.audit_pending = 0;
	bake.boxes_count = bake.boxes_all = 0;
	bake.holding = bake.letting = bake.hold_whole = bake.hold_scene_waits = 0;
	bake.hold_dropped = bake.light_waited = 0;
	bake.near_wanted++;
	bake.grid_generation++;
	if (sources_only)
	{
		xgpu_vulkan_lt2_buffer_free(bake.texels);
		xgpu_vulkan_lt2_buffer_free(bake.texels_shown);
		xgpu_vulkan_lt2_buffer_free(bake.list);
		xgpu_vulkan_lt2_buffer_free(bake.lamps_shown);
		bake.texels = bake.texels_shown = bake.list = bake.lamps_shown = NULL;
		bake.room = 0;
		if (xgpu_vulkan_pt_wavefront() && bake.near_room > 0)
		{
			xgpu_vulkan_lt2_buffer_free(bake.lamps);
			bake.lamps = NULL;
			bake.lamps_bytes = 0;
			bake.near_room = 0;
			bake.lamps_uploaded = bake.lamp_written = 0;
		}
		host_logf(HOST_LOG_INFO, xgpu_vulkan_pt_wavefront() ?
			"vulkan: source-lit PT: preparing live emitters" :
			"vulkan: source-lit PT: preparing live emitters and per-triangle lamp proposals");
	}
}

void xgpu_vulkan_lt2_bake_begin(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t *row = frame->common->lane[LT2_LANE_STILL], texels;
	struct xgpu_vulkan_image *sky = xgpu_vulkan_lt_sky_image();
	struct xgpu_vulkan_image *sky_mip = xgpu_vulkan_lt_sky_mip_image();
	uint64_t made = 0, inputs;

	memset(row, 0, sizeof(frame->common->lane[0]));
	bake.present = 0;
	bake.ready_shown = 0;
	lt2_bake_settings();
	lt2_bake_mode(xgpu_vulkan_pt_sources_only() && !bake.audit_dir[0]);
	/* (w's bit 1: the still light anchored to the lightmaps, lt/lt2_still.glsl's lt2_still_anchor_on) */
	row[3] = !bake.sources_only && bake.anchor_on ? 2u : 0u;
	if (!bake.sources_only && bake.anchor_on)
	{
		uint32_t pages, loaded;

		xgpu_vulkan_rt_store_lightmaps(&pages, &loaded);
		if (pages != bake.anchor_pages || loaded != bake.anchor_loaded)
		{
			host_logf(HOST_LOG_INFO, "vulkan: lt2 still: %u of %u lightmap pages loaded for the anchor", loaded,
				pages);
			bake.anchor_pages = pages;
			bake.anchor_loaded = loaded;
		}
	}
	/* (the drawn sky's map, for lt2's lanes that see the sky as drawn: the
	reflections, the air; the bake and lane G's probes read the sky tag's) */
	if (sky)
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY, sky);
	if (sky_mip)
		xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_SKY_MIP, sky_mip);
	/* (no lattice this frame (no structure in its scene: a load's frames):
	the bake kept as it is, unread, till it is back) */
	/* Pure wavefront PT never reads the 2M-texel bake lattice or lt2_bake_near:
	 * bind only the BSP mesh metadata in O(1) to eliminate the ~500 ms BSP-switch stall. */
	texels = (bake.sources_only && xgpu_vulkan_pt_wavefront()) ?
		xgpu_vulkan_rt_store_metadata_only(&made) :
		xgpu_vulkan_rt_store_lattice(bake.texels_most, &made);
	bake.have_lattice = texels != 0;
	if (!texels)
		return;
	if (!bake.sources_only && !lt2_bake_texel_buffers(texels))
		return;
	/* (a new lattice: a new structure, or the same made again; its bake
	from its cache or made) */
	if (made != bake.made || texels != bake.count || bake.state == LT2_BAKE_NONE)
	{
		lt2_bake_read_stop();
		bake.made = made;
		bake.count = texels;
		bake.state = LT2_BAKE_WAITING;
		if (bake.glows_made != made)
		{
			bake.glows_measured = 0;
			bake.sources_how = NULL;
		}
		if (bake.object_glows_made != made)
			bake.object_glows_measured = 0;
		bake.ready = 0;
		bake.sources_settled_logged = 0;
		bake.waited = bake.steady = 0.0f;
		bake.waited_frames = 0;
		bake.inputs = 0;
		bake.key[0] = bake.key[1] = 0;
		bake.boxes_count = bake.boxes_all = 0;
		bake.differ = bake.shown = bake.seed = 0;
		bake.shown_held = 0;
		bake.inputs_said = 0;
		if (!xgpu_vulkan_rt_store_info(&bake.mesh, &bake.triangles, bake.geometry))
		{
			bake.state = LT2_BAKE_NONE;
			return;
		}
		{
			struct timespec now;

			clock_gettime(CLOCK_MONOTONIC, &now);
			bake.audit_lattice = (double)now.tv_sec + (double)now.tv_nsec * 1.0e-9;
		}
		bake.near_wanted++;
		bake.grid_generation++; /* New occluders even with identical lamps. */
	}
	/* (the lamps' buffer's room for the triangles' near lamps, made again
	for more triangles, a quarter more: its lamps written again. Live
	wavefront PT reads only lamp records [0 .. LT2_BAKE_LAMP_WORDS - 1]
	and bake.lamp_bvh, never the per-triangle LT2_BAKE_NEAR tail; skip
	that 128 B/tri allocation and grow on demand if Hybrid or megakernel
	PT ever needs lt2_bake_near.) */
	{
		int skip_near = bake.sources_only && xgpu_vulkan_pt_wavefront();

		if (!bake.lamps || (!skip_near && bake.near_room < bake.triangles))
		{
			uint32_t room = skip_near ? 0u : (bake.triangles + bake.triangles / 4u);
			uint32_t bytes = (LT2_BAKE_LAMP_WORDS + room * LT2_BAKE_NEAR) * (uint32_t)sizeof(uint32_t);
			struct xgpu_vulkan_buffer *lamps;

			xgpu_vulkan_buffer_async_hint(1);
			lamps = xgpu_vulkan_lt2_buffer(bytes);
			xgpu_vulkan_buffer_async_hint(0);

			if (!lamps)
				return;
			xgpu_vulkan_lt2_buffer_free(bake.lamps);
			xgpu_vulkan_lt2_buffer_free(bake.lamps_shown);
			bake.lamps = lamps;
			bake.lamps_shown = NULL;
			bake.lamps_bytes = bytes;
			bake.shown_held = 0;
			bake.near_room = room;
			bake.lamps_uploaded = bake.lamp_written = 0;
		}
	}
	if (!bake.sources_only && !bake.lamps_shown)
	{
		xgpu_vulkan_buffer_async_hint(1);
		bake.lamps_shown = xgpu_vulkan_lt2_buffer(bake.lamps_bytes);
		xgpu_vulkan_buffer_async_hint(0);
		if (!bake.lamps_shown)
			return;
	}
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 2, bake.list);
	lt2_bake_bind(frame, 0);
	/* (the still objects, XGPU_VULKAN_INSTANCE_STILL: their set in the
	key; those that came or went since the last frame baked again, a
	demoted one's place too; a set that changes before the bake begins
	keeps it waiting) */
	if (!bake.sources_only)
	{
		uint64_t before[2];

		memcpy(before, bake.still_set, sizeof(before));
		/* (the set's changes judged against what the bake holds, not the
		frame before's (lt2_bake_against); and with the bake's own once
		steady, lt2_bake_differ, not frame by frame meanwhile: a level's
		lists filling in as it loads) */
		(void)xgpu_vulkan_rt_store_still(bake.still_set, NULL, 0, 1);
		if (memcmp(before, bake.still_set, sizeof(before)))
		{
			bake.steady = 0.0f;
			if (!bake.differ && (bake.state == LT2_BAKE_STARTING || bake.state == LT2_BAKE_BAKING ||
				bake.state == LT2_BAKE_WHOLE))
				(void)lt2_bake_against(NULL, NULL);
		}
	}
	/* (a frame's time at most a tenth of a second: a load's long frames
	are not seconds the scene's lists had to fill in) */
	{
		float delta = frame->delta > 0.0f ? (frame->delta < 0.1f ? frame->delta : 0.1f) : 0.0f;

		bake.waited += delta;
		bake.steady += delta;
		bake.waited_frames++;
	}
	/* Try loading cached structure glow measurements (memory LRU or disk) before
	building the Frame-0 lamp table so BSP switches never suffer a 1-frame blackout. */
	lt2_bake_glows_try_preload();
	/* (the lamps made again where what they come from changed; the bake
	again only where they did: a set sent again the same is the same) */
	inputs = lt2_bake_inputs() ^ bake.made;
	if (inputs != bake.inputs)
	{
		uint64_t before[2];

		bake.inputs = inputs;
		memcpy(before, bake.lights, sizeof(before));
		lt2_bake_lamps_make();
		if (xgpu_vulkan_pt_wavefront())
			lt2_bake_grid_update();
		if (!memcmp(before, bake.lights, sizeof(before)) && bake.lamp_written)
		{
			bake.lamps_uploaded = 1;
			/* A fixture can change its GPU row while its index and power
			stay the same. Its local proposals and history then expire. */
			if (xgpu_vulkan_pt_on())
				bake.near_wanted++;
		}
		bake.lamp_written = 1;
		/* (a whole bake under way begun again (from the means it has),
		and a whole one in the lattice's first seconds (the level's
		emitters' set coming in after its first frames); a whole one kept
		later: what a light's change reaches is lane D's boxes', baked again
		from them, lt2_bake_boxes) */
		if (memcmp(before, bake.lights, sizeof(before)))
		{
			bake.steady = 0.0f;
			if (!bake.sources_only && (((bake.state == LT2_BAKE_STARTING || bake.state == LT2_BAKE_BAKING) &&
				!bake.list_mode) || (bake.state == LT2_BAKE_WHOLE && bake.waited < LT2_BAKE_DIFFER_SECONDS)))
			{
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the still lights changed: begun again (emitters %u to %u "
					"triangles, set %u to %u%s; the structure's self-lit %u to %u%s; lane D's %u to %u%s; suns and sky "
					"lights %u to %u%s)", bake.parts_before[0], bake.parts[0], bake.parts_before[1], bake.parts[1],
					bake.parts_hash_before[0] != bake.parts_hash[0] ? ", changed" : "", bake.parts_before[2],
					bake.parts[2], bake.parts_hash_before[1] != bake.parts_hash[1] ? ", changed" : "",
					bake.parts_before[3], bake.parts[3], bake.parts_hash_before[2] != bake.parts_hash[2] ? ", changed" :
					"", bake.parts_before[4], bake.parts[4], bake.parts_hash_before[3] != bake.parts_hash[3] ?
					", changed" : "");
				bake.state = LT2_BAKE_WAITING;
			}
		}
	}
	/* (the buffers' writes here, before the frame's dispatches name them:
a buffer a submission has read is renamed by a write, a whole copy) */
	if (!bake.lamps_uploaded)
	{
		xgpu_vulkan_buffer_write(bake.lamps, 0, lamp_words, bake.lamp_used * (uint32_t)sizeof(uint32_t), 0);
		bake.lamps_uploaded = 1;
		bake.near_wanted++;
		/* Wave 63B: One-time static fixture cover-glass absorption for PT emitters. */
		if (xgpu_vulkan_pt_on() && bake.lamp_count > 0u)
		{
			uint32_t groups[3] = { (bake.lamp_count + 63u) / 64u, 1u, 1u };
			uint32_t params[4] = { bake.lamp_count, 0u, 0u, 0u };
			int written[1] = { LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL + 1) };

			xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, bake.lamps);
			(void)xgpu_vulkan_lt2_dispatch(frame, "lt2_bake_lamp_covers.comp", groups,
				params, sizeof(params), written, 1);
			lt2_bake_bind(frame, 0);
		}
	}
	if (xgpu_vulkan_pt_wavefront() && bake.lamp_count > 0u && bake.lamp_bvh_words)
	{
		int need_bvh_pvs = bake.lamp_bvh_pvs_gen != pt_cluster_pvs_generation();

		if (!need_bvh_pvs && !bake.lamp_bvh_pvs_matched && pt_cluster_pvs_ready())
		{
			uint32_t pi;

			for (pi = 0u; pi < bake.lamp_bvh_probe_count; pi++)
			{
				const float *pp = bake.lamp_bvh_probes[pi];
				const float *pn = (pp[3] != 0.0f || pp[4] != 0.0f || pp[5] != 0.0f) ? (pp + 3) : NULL;

				if (pt_cluster_at_lamp(pp, pn) >= 0)
				{
					need_bvh_pvs = 1;
					break;
				}
			}
		}
		if (need_bvh_pvs)
		{
			bake.grid_generation++;
			lt2_bake_lamp_bvh_build();
		}
	}
	if (!bake.lamp_bvh_uploaded && bake.lamp_bvh_words && bake.lamp_bvh_used >= LT2_LAMP_BVH_HEADER)
	{
		uint32_t bvh_bytes = bake.lamp_bvh_used * (uint32_t)sizeof(uint32_t);

		if (!bake.lamp_bvh || bake.lamp_bvh_bytes < bvh_bytes)
		{
			uint32_t alloc_bytes = bvh_bytes < 4096u ? 4096u : (bvh_bytes + bvh_bytes / 4u);
			struct xgpu_vulkan_buffer *bvh;

			xgpu_vulkan_buffer_async_hint(1);
			bvh = xgpu_vulkan_lt2_buffer(alloc_bytes);
			xgpu_vulkan_buffer_async_hint(0);
			if (bvh)
			{
				xgpu_vulkan_lt2_buffer_free(bake.lamp_bvh);
				bake.lamp_bvh = bvh;
				bake.lamp_bvh_bytes = alloc_bytes;
			}
		}
		if (bake.lamp_bvh && bake.lamp_bvh_bytes >= bvh_bytes)
		{
			xgpu_vulkan_buffer_write(bake.lamp_bvh, 0, bake.lamp_bvh_words, bvh_bytes, 0);
			bake.lamp_bvh_uploaded = 1;
		}
	}
	if (bake.sources_only)
	{
		bake.present = bake.state != LT2_BAKE_NONE;
		lt2_bake_sources_settle();
		return;
	}
	/* (a reload's bake kernel drawn from now (the replay's rt_reload,
	debug.agent_link's reload): the bake begun again with it, its key with
	the new kernels' code, so its file is the new code's, never the old
	bake read back; a reload of other kernels leaves it) */
	{
		unsigned stamp = xgpu_vulkan_lt2_kernels_stamp(lt2_bake_kernels,
			(int)(sizeof(lt2_bake_kernels) / sizeof(lt2_bake_kernels[0])));

		if (stamp != bake.kernels_stamp)
		{
			bake.kernels_stamp = stamp;
			if (bake.state == LT2_BAKE_STARTING || bake.state == LT2_BAKE_BAKING || bake.state == LT2_BAKE_WHOLE)
			{
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: a bake kernel reloaded: begun again with it");
				bake.state = LT2_BAKE_WAITING;
			}
		}
	}
	/* (a new lattice, or other lights: a whole bake begun at once,
	the lights as they are now, its file read beside it where there is
	one; the still set compared with the bake's own once it is steady),
	once its inputs are whole (lt2_bake_inputs_whole) */
	/* (and once the glows are measured, the lamps with them: else a bake
	begun again for them a few frames in, or one read from its file that is
	not theirs; at most LT2_BAKE_DIFFER_SECONDS) */
	if (bake.state == LT2_BAKE_WAITING && lt2_bake_inputs_whole() &&
		((bake.glows_measured && bake.object_glows_measured) || bake.waited >= LT2_BAKE_DIFFER_SECONDS))
		lt2_bake_full();
	/* (the file's texels read: uploaded, unpacked at the draw, the bake
	under way shown till then) */
	if (bake.loading == 1)
	{
		int read = lt2_bake_read_done(0);

		if (read == 1 && lt2_bake_upload())
			bake.loading = 2;
		else if (read >= 0)
		{
			host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: not read from %s", loader.path);
			lt2_bake_read_stop();
		}
	}
	/* (the still set compared with the bake's own once it has stayed the
	same a while, or at most LT2_BAKE_DIFFER_SECONDS after the lattice) */
	if (bake.differ && !bake.loading && (bake.state == LT2_BAKE_BAKING || bake.state == LT2_BAKE_WHOLE) &&
		(bake.steady >= LT2_BAKE_STEADY_SECONDS || bake.waited >= LT2_BAKE_DIFFER_SECONDS))
		lt2_bake_differ();
	if (bake.state == LT2_BAKE_WHOLE && !bake.save_pending)
		lt2_bake_boxes();
	bake.present = bake.state != LT2_BAKE_NONE;
	bake.ready_shown = (bake.ready || bake.shown_held) && bake.present;
	bake.serial_shown = bake.shown_held ? bake.shown_serial : bake.serial;
	row[0] = (uint32_t)bake.ready_shown;
	row[1] = bake.count;
	row[2] = bake.mesh;
	/* (a whole bake under way (its first pass in this frame's draw where
	it starts from nothing), or a file unpacked in this frame's draw: the
	still image shows its means so far, lt/lt2_still.glsl's lt2_still_shown,
	every texel of them sampled) */
	/* (with a bake shown held apart, it alone: what it was made with) */
	if (bake.shown_held)
		row[3] = (bake.anchor_on ? 2u : 0u) | (bake.anchor_on && bake.shown_alpha ? 4u : 0u) | (bake.sun_cap ? 8u : 0u) |
			(bake.anchor_on && bake.shown_power ? 16u : 0u);
	else
		row[3] = (uint32_t)(bake.present && (bake.loading == 2 || ((bake.state == LT2_BAKE_STARTING ||
			bake.state == LT2_BAKE_BAKING) && !bake.list_mode))) | (bake.anchor_on ? 2u : 0u) |
			(bake.anchor_on && bake.alpha_made && bake.alpha_serial == bake.serial ? 4u : 0u) |
			(bake.sun_cap ? 8u : 0u) | (bake.anchor_on && bake.power_made && bake.power_serial == bake.serial ? 16u : 0u);
}

/* the suns apart (lt/lt2_still.glsl's "the sun apart"): once a whole bake is
there, made or read, Classic's light other than the sun's against the
bake's, lt/lt2_bake_alpha.comp's alpha and alpha_lo, in the scratch past
its texels; the still image takes the suns apart from the next frame */
static void lt2_bake_alpha(struct xgpu_vulkan_lt2_frame *frame)
{
	if (!bake.anchor_on || bake.state != LT2_BAKE_WHOLE || bake.list_mode ||
		(bake.alpha_made && bake.alpha_serial == bake.serial))
		return;
	/* (after the glows' shares, where they are apart: alpha is of the
	bake's light as the anchor then takes it) */
	if (bake.remaster && !(bake.power_made && bake.power_serial == bake.serial))
		return;
	if (lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, lt2_bake_alpha_words(bake.count), 0u, 0u,
			LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)) &&
		lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, bake.count, 0u, 3u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)) &&
		lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, bake.count, 0u, 1u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)) &&
		lt2_bake_run(frame, "lt2_bake_alpha.comp", 0u, 1u, 0u, 2u, LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
	{
		bake.alpha_serial = bake.serial;
		bake.alpha_made = 1;
	}
}

/* the lamps apart (lt/lt2_still.glsl's "the lamps apart": the glows'):
once a whole bake is there, made or read, each texel's share of its lamps'
light that is the glows' (lt/lt2_bake_power.comp, a slice a frame); the
still image takes them apart once it is made, the frame after. With the
Remaster's terms off the bake holds no glow: none apart, no pass */
static void lt2_bake_power(struct xgpu_vulkan_lt2_frame *frame)
{
	uint32_t n;

	if (!bake.anchor_on || !bake.remaster || bake.state != LT2_BAKE_WHOLE || bake.list_mode ||
		(bake.power_made && bake.power_serial == bake.serial))
		return;
	if (bake.power_serial != bake.serial)
	{
		bake.power_serial = bake.serial;
		bake.power_made = 0;
		bake.power_next = 0;
	}
	/* (its samples draw from the triangles' near lamps: made first where a
	bake read from its file has none yet) */
	if (!lt2_bake_near(frame))
		return;
	n = bake.count - bake.power_next < LT2_BAKE_POWER_SLICE ? bake.count - bake.power_next : LT2_BAKE_POWER_SLICE;
	if (n && !lt2_bake_run(frame, "lt2_bake_power.comp", bake.power_next, n, 0u, 3u,
		LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
		return;
	bake.power_next += n;
	if (bake.power_next < bake.count)
		return;
	bake.power_made = 1;
	host_logf(HOST_LOG_INFO, "vulkan: lt2 still: the glows' light apart from the anchor (%u lamps, %u texels)",
		bake.lamp_count, bake.count);
}

/* Live PT sees the same fixtures as the current light grid, even while a
diagnostic still image shows the previous completed bake. When pure wavefront PT
uses the 64x64x32 world-space lamp grid (need_near == 0), skip the ~40ms per-triangle
lt2_bake_near.comp rebuild completely. */
int xgpu_vulkan_lt2_pt_sources_draw(struct xgpu_vulkan_lt2_frame *frame, int need_near)
{
	if (!bake.present)
		return !bake.have_lattice && lt2_bake_lights_bound(frame);
	xgpu_vulkan_lt2_set_buffer(frame, LT2_BUFFER_OWN_STILL + 1, bake.lamps);
	if (bake.sources_only)
	{
		lt2_bake_glows(frame);
		lt2_bake_object_glows(frame);
		lt2_bake_sources_settle();
	}
	if (!need_near)
	{
		if (!lt2_bake_lights_bound(frame))
			return 0;
		bake.near_made = bake.near_wanted;
		return 1;
	}
	return lt2_bake_near(frame);
}

void xgpu_vulkan_lt2_still_draw(struct xgpu_vulkan_lt2_frame *frame, int draw_images)
{
	uint32_t groups[3];
	int written[3] = { LT2_IMAGE_STILL, LT2_IMAGE_STILL_DIRECTION, LT2_IMAGE_STILL_ANCHOR };

	if (bake.sources_only)
		return;
	if (bake.present && bake.texels && bake.lamps && bake.list)
	{
		const float (*boxes)[2][3] = NULL;
		int changed = xgpu_vulkan_lt2_lights_changed(&boxes);

		/* (the bake's own work on the bake under way's buffers) */
		lt2_bake_bind(frame, 1);

		/* (what lane D's lights' changes reach this frame: baked again
		once the bake is whole, lt2_bake_boxes) */
		if (changed > 0 && boxes)
			xgpu_vulkan_lt2_bake_changed(boxes, changed);
		/* (a file read beside the bake: its texels unpacked from the
		upload over the bake under way, then its whole light frozen from
		them, below; its still set the one compared with the scene's) */
		if (bake.loading == 2)
		{
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, bake.load_image);
			if (lt2_bake_run(frame, "lt2_bake_unpack.comp", 0u, bake.count, 0u, LT2_BAKE_PACK_WIDTH,
				LT2_WRITES_BUFFER(LT2_BUFFER_OWN_STILL)))
			{
				host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: %u texels read from %s", bake.count, loader.path);
				bake.refreeze = 1;
				bake.state = LT2_BAKE_WHOLE;
				bake.serial++;
				bake.ready = bake.shown = 1;
				bake.save_pending = bake.seed = 0;
				bake.list_mode = 0;
				memcpy(file_set, read_set, sizeof(read_set[0]) * read_set_count);
				file_set_count = read_set_count;
				file_set_made = bake.made;
				bake.differ = 1;
			}
			xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_OWN_STILL, NULL);
			xgpu_vulkan_lt2_image_free(bake.load_image);
			bake.load_image = NULL;
			bake.loading = 0;
		}
		if (bake.state == LT2_BAKE_WHOLE && bake.refreeze && !bake.list_mode &&
			lt2_bake_all(frame, "lt2_bake_freeze.comp", LT2_BAKE_KEEP))
			bake.refreeze = 0;
		if (bake.state == LT2_BAKE_STARTING)
			lt2_bake_empty(frame);
		if (bake.state == LT2_BAKE_BAKING)
			lt2_bake_slice(frame);
		if (bake.state == LT2_BAKE_WHOLE && bake.save_pending)
			lt2_bake_save(frame);
		if (bake.state == LT2_BAKE_WHOLE && bake.audit_pending)
			lt2_bake_audit_dump(frame);
		/* (the glows measured, at the draw: lt2_bake_glows) */
		lt2_bake_glows(frame);
		lt2_bake_object_glows(frame);
		if (!bake.refreeze)
		{
			lt2_bake_power(frame);
			lt2_bake_alpha(frame);
		}
		lt2_bake_show(frame);
		lt2_bake_bind(frame, 0);
	}

	/* PT samples the emitter table and traces its own lighting. Its replay
	mask can still read the per-pixel bake coverage. */
	if (!draw_images || xgpu_vulkan_lt2_bake_holding())
		return;
	bake.still = xgpu_vulkan_lt2_image(bake.still, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	bake.direction = xgpu_vulkan_lt2_image(bake.direction, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	bake.anchor = xgpu_vulkan_lt2_image(bake.anchor, XGPU_VULKAN_FORMAT_RGBA16F, frame->width, frame->height);
	if (!bake.still || !bake.direction || !bake.anchor)
		return;
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL, bake.still);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL_DIRECTION, bake.direction);
	xgpu_vulkan_lt2_set_image(frame, LT2_IMAGE_STILL_ANCHOR, bake.anchor);
	groups[0] = (uint32_t)(frame->rectangle[2] - frame->rectangle[0] + 7) / 8;
	groups[1] = (uint32_t)(frame->rectangle[3] - frame->rectangle[1] + 7) / 8;
	groups[2] = 1;
	if (xgpu_vulkan_lt2_dispatch(frame, "lt2_still.comp", groups, NULL, 0, written, 3))
		frame->still = bake.still;
}

void xgpu_vulkan_lt2_bake_prepare(void)
{
	xgpu_vulkan_lt2_kernel_prepare("lt2_glow_measure.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_object_glow.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_glow_draw.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_lamp_covers.comp");
	if (xgpu_vulkan_pt_sources_only() && xgpu_vulkan_pt_wavefront())
		return;
	xgpu_vulkan_lt2_kernel_prepare("lt2_still.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_alpha.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_power.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_clear.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_freeze.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_smooth.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_stitch.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_pack.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_unpack.comp");
	xgpu_vulkan_lt2_kernel_prepare("lt2_bake_near.comp");
	if (getenv("HALO_LT2_AUDIT") && *getenv("HALO_LT2_AUDIT"))
		xgpu_vulkan_lt2_kernel_prepare("lt2_bake_audit.comp");
}

/* (not yet in the contract's header: lane G's) one more each time a bake is
made whole: a whole one (or read from the cache), or the texels of
bake_changed's boxes baked again; a reader that saw a change compares it
with the number it had then */
/* (as the frame's kernels see the bake: _begin's. A reader that starts work
on the bake's readiness in its draw (lane H's reflection scales measured
from it, lane G's probes filled) reads it with its kernels, whose uniforms'
row was made in _begin: a bake made whole later in the frame (its last
slice, in _still_draw) is no bake to them until the next frame's) */
uint32_t xgpu_vulkan_lt2_bake_serial(void)
{
	return bake.serial_shown;
}

uint64_t xgpu_vulkan_lt2_bake_grid_generation(void)
{
	return bake.present ? bake.grid_generation : 0;
}

uint64_t xgpu_vulkan_lt2_bake_lamps_generation(void)
{
	return bake.present ? bake.near_made : 0;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_bake_lamps(void)
{
	return bake.present ? bake.lamps : NULL;
}

struct xgpu_vulkan_buffer *xgpu_vulkan_lt2_bake_lamp_bvh(void)
{
	const char *env = getenv("HALO_PT_LAMP_BVH");

	if (env && !strcmp(env, "0"))
		return NULL;
	return (bake.present && bake.lamp_bvh && bake.lamp_bvh_uploaded) ? bake.lamp_bvh : NULL;
}

uint32_t xgpu_vulkan_lt2_bake_lamp_count(void)
{
	return bake.present ? bake.lamp_count : 0u;
}

int xgpu_vulkan_lt2_bake_lattice(void)
{
	return bake.present;
}

int xgpu_vulkan_lt2_bake_ready(void)
{
	return bake.ready_shown;
}

static int lt2_sources_ready(void)
{
	/* A completed measurement clears inputs. The following begin publishes
	its lamps, and (outside live wavefront PT) the draw builds near lists
	for that generation. Live wavefront PT reads bake.lamps + lamp_bvh
	uploaded in bake_begin and never needs an extra held frame waiting for
	lt2_bake_near. */
	return bake.present && bake.lamps_uploaded && bake.inputs &&
		(xgpu_vulkan_pt_wavefront() || bake.near_made == bake.near_wanted) &&
		bake.glows_measured && bake.object_glows_measured &&
		lt2_bake_inputs_whole();
}

int xgpu_vulkan_lt2_bake_settled(void)
{
	if (bake.sources_only)
		return lt2_sources_ready();
	return bake.state == LT2_BAKE_WHOLE && !bake.list_mode && !bake.loading;
}

static uint64_t lt2_bake_now(void)
{
	struct timespec now;

	clock_gettime(CLOCK_MONOTONIC, &now);
	return (uint64_t)now.tv_sec * 1000000000ull + (uint64_t)now.tv_nsec;
}

/* (a hold the game still asks after: each picture it draws while it holds
asks, so one not asked after for a quarter of a second has ended, whatever
the loading screen; the frames of a hold are never shown) */
int xgpu_vulkan_lt2_bake_holding(void)
{
	/* (and only until the bake is whole: then every lane again, so that the
	light is whole before the hold lets go, lt2_bake_hold_light) */
	/* (nor once it has answered whole: a BSP switched to ends its wait at
	that answer and its next frame is shown, whatever comes after it (d20's
	BSP 3's lights a script takes away as its play begins: its bake begun
	again a frame later, a held frame shown, its light left out) */
	return bake.holding && bake.hold_asked && lt2_bake_now() - bake.hold_asked < 250000000ull &&
		!bake.hold_whole && !xgpu_vulkan_lt2_bake_settled();
}

/* the share of the bake under way made (0 to 1; 1 whole, though it may not
be settled yet) */
static double lt2_bake_done(void)
{
	uint32_t work = bake.list_mode ? bake.list_count : bake.count;

	if (bake.state == LT2_BAKE_WHOLE)
		return 1.0;
	if (bake.state != LT2_BAKE_BAKING || !work || !bake.samples)
		return 0.0;
	return ((double)bake.pass * work + bake.next) / ((double)bake.samples * work);
}

/* whether lt2's light is whole again for a hold to let go: drawn whole
LT2_BAKE_HOLD_WHOLE_FRAMES frames in a row since the last frame it left
its lanes out of (none: at once), and lane H's reflection scales made for
the bake shown, so that the level comes up with its light and its
reflections' scales, not the sky over an empty world for a frame (a hold's
frame, whose light lt2 left out: the game shows the frame it drew before
asking) or a reflections' change a few frames in. Waited for at most
LT2_BAKE_HOLD_LIGHT_SECONDS, said in the log (lt2 drawing nothing) */
static int lt2_bake_hold_light(uint64_t now)
{
	uint32_t needed = bake.sources_only ? 1u : LT2_BAKE_HOLD_WHOLE_FRAMES;
	int reflect_ok = bake.sources_only || !xgpu_vulkan_lt2_reflect_scale_pending();

	if (xgpu_vulkan_lt2_whole_frames() >= needed && reflect_ok)
	{
		bake.light_waited = 0;
		return 1;
	}
	if (!bake.light_waited)
		bake.light_waited = now;
	if ((double)(now - bake.light_waited) * 1.0e-9 < LT2_BAKE_HOLD_LIGHT_SECONDS)
		return 0;
	host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: the light not whole after %.0f s of letting the hold go (%u frames "
		"drawn whole, the reflections' scales %s): let go", LT2_BAKE_HOLD_LIGHT_SECONDS,
		xgpu_vulkan_lt2_whole_frames(),
		bake.sources_only ? "skipped (source-lit PT)" :
		(xgpu_vulkan_lt2_reflect_scale_pending() ? "still being made" : "made"));
	bake.light_waited = 0;
	return 1;
}

/* the hold's answer while it lets go (lt2_bake_hold_light): held, the bake's
progress (no kind: a BSP switched to waits on, lt2_bake_hold.c) */
static uint32_t lt2_bake_hold_letting(uint64_t now)
{
	double done = lt2_bake_done();

	bake.letting = 1;
	bake.letting_asked = now;
	return XGPU_STREAM_BAKE_HOLD_HELD | (uint32_t)((done < 1.0 ? done : 1.0) * 1000.0);
}

uint32_t xgpu_vulkan_lt2_bake_hold(int screen)
{
	uint64_t now;
	double done, elapsed, left;
	uint32_t permille, seconds, kind;

	lt2_bake_settings();
	if (!(bake.hold_most > 0.0f))
		return 0u;
	now = lt2_bake_now();
	/* (no wait for the light while the bake is not whole, nor letting go:
	lt2_bake_hold_light's wait from when it is) */
	if (!xgpu_vulkan_lt2_bake_settled() && !bake.letting)
		bake.light_waited = 0;
	/* (letting go, decided below: held until lt2's light is whole again;
	one not asked after for a quarter of a second is over) */
	if (bake.letting && now - bake.letting_asked > 250000000ull)
		bake.letting = 0;
	if (bake.letting)
	{
		if (!lt2_bake_hold_light(now))
			return lt2_bake_hold_letting(now);
		bake.letting = 0;
		return 0u;
	}
	/* (no lattice drawn yet: the level's structure may come into the scene
	a frame or two after its first picture; none in LT2_BAKE_HOLD_SCENE_FRAMES
	(lt2 off, no ray queries, its kernels not made yet, a level of no
	structure): nothing to hold for) */
	if (!bake.present || bake.state == LT2_BAKE_NONE)
	{
		int pt_wf = (bake.sources_only || (xgpu_vulkan_pt_sources_only() && !bake.audit_dir[0])) &&
			xgpu_vulkan_pt_wavefront();
		int scene_limit = pt_wf ? LT2_BAKE_HOLD_SCENE_FRAMES_PT : LT2_BAKE_HOLD_SCENE_FRAMES;

		if (++bake.hold_scene_waits <= scene_limit)
			return XGPU_STREAM_BAKE_HOLD_HELD;
		if (bake.holding && screen)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: no structure to bake in %d frames: the loading screen let go",
				scene_limit);
		bake.hold_scene_waits = 0;
		bake.holding = 0;
		return 0u;
	}
	if (bake.hold_dropped == bake.made)
		return 0u;
	/* (settled: whole, its file unpacked, the still set compared with its
	own, and its lights and set steady a while: nothing more to bake) */
	/* (and its file written: a game that quits then, debug.lt2_bake_maps's,
	keeps it) */
	if (xgpu_vulkan_lt2_bake_settled() && (bake.sources_only || (!bake.differ &&
		bake.steady >= LT2_BAKE_STEADY_SECONDS && !bake.save_pending && lt2_bake_writer_free())))
	{
		int light = lt2_bake_hold_light(now);

		if (bake.holding && screen)
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: settled after %.1f s of the loading screen: let go%s",
				(double)(now - bake.hold_began) * 1.0e-9, light ? "" : " once lt2's light is whole again");
		if (screen)
			bake.holding = 0;
		bake.hold_scene_waits = 0;
		return light ? 0u : lt2_bake_hold_letting(now);
	}
	/* (what kind of wait: whole, its steady second left (its file read);
	or a bake made from nothing, past the lattice's first second (no file
	of its key once its lights came in): a hold of seconds) */
	/* (whole only once lt2's light is too: a BSP switched to ends its wait
	then, lt2_bake_hold.c) */
	kind = bake.state == LT2_BAKE_WHOLE && !bake.list_mode && !bake.loading && !bake.save_pending &&
		lt2_bake_hold_light(now) ? XGPU_STREAM_BAKE_HOLD_WHOLE : (bake.state == LT2_BAKE_STARTING ||
		bake.state == LT2_BAKE_BAKING) && !bake.list_mode && !bake.loading && bake.waited >= LT2_BAKE_STEADY_SECONDS ?
		XGPU_STREAM_BAKE_HOLD_FRESH : 0u;
	done = lt2_bake_done();
	/* (asked with no loading screen up: what it is, no hold counted) */
	if (!screen)
		return XGPU_STREAM_BAKE_HOLD_HELD | kind | (uint32_t)(done * 1000.0);
	/* (a hold not asked after since it was let go of by the game (a BSP
	switched to, whole before settled): a new one) */
	if (bake.holding && now - bake.hold_asked > 250000000ull)
		bake.holding = 0;
	bake.hold_asked = now;
	if (!bake.holding)
	{
		bake.holding = 1;
		bake.hold_whole = 0;
		bake.hold_said = 0;
		bake.hold_began = bake.hold_moved = now;
		bake.hold_done = done;
		if (bake.sources_only)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit PT: the loading screen waits for emitter measurements");
		else
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: the loading screen held for the bake (%u texels, %u samples each; "
				"at most %.0f s, HALO_LT2_BAKE_HOLD)", bake.count, bake.samples, (double)bake.hold_most);
	}
	if (done > bake.hold_done)
	{
		bake.hold_done = done;
		bake.hold_moved = now;
	}
	elapsed = (double)(now - bake.hold_began) * 1.0e-9;
	if (elapsed > (double)bake.hold_most || (double)(now - bake.hold_moved) * 1.0e-9 > LT2_BAKE_HOLD_IDLE_SECONDS)
	{
		host_logf(HOST_LOG_WARN, "vulkan: lt2 bake: not settled after %.0f s of the loading screen (%.0f%% made, %s): "
			"let go, the bake goes on as the level plays", elapsed, done * 100.0,
			elapsed > (double)bake.hold_most ? "the hold's most" : "no progress");
		bake.hold_dropped = bake.made;
		bake.holding = 0;
		bake.hold_scene_waits = 0;
		return lt2_bake_hold_light(now) ? 0u : lt2_bake_hold_letting(now);
	}
	/* (the seconds left at the pace so far, once it is known) */
	left = done > 0.02 && done < 1.0 ? elapsed * (1.0 - done) / done : 0.0;
	/* (its progress logged every two seconds of it) */
	if ((uint64_t)(elapsed / 2.0) != bake.hold_said)
	{
		bake.hold_said = (uint64_t)(elapsed / 2.0);
		if (bake.sources_only)
			host_logf(HOST_LOG_INFO, "vulkan: source-lit PT: held %.0f s waiting for emitters "
				"(glows %s, object glows %s, inputs %s)", elapsed,
				bake.glows_measured ? "ready" : "measuring",
				bake.object_glows_measured ? "ready" : "measuring",
				lt2_bake_inputs_whole() ? "ready" : "waiting");
		else
			host_logf(HOST_LOG_INFO, "vulkan: lt2 bake: held %.0f s: %.0f%% made (pass %u of %u%s), %.0f texel samples a "
				"frame at %.3f ms of GPU time a million, about %.0f s left", elapsed, done * 100.0, bake.pass, bake.samples,
				bake.state == LT2_BAKE_BAKING ? "" : ", not baking", (double)bake.slice, bake.ms_per_million, left);
	}
	permille = (uint32_t)(done * 1000.0);
	seconds = left < 65535.0 ? (uint32_t)(left + 0.5) : 65535u;
	if (kind == XGPU_STREAM_BAKE_HOLD_WHOLE)
		bake.hold_whole = 1;
	return XGPU_STREAM_BAKE_HOLD_HELD | kind | (permille > 1000u ? 1000u : permille) |
		(seconds << XGPU_STREAM_BAKE_HOLD_SECONDS_SHIFT);
}

void xgpu_vulkan_lt2_bake_changed(const float (*boxes)[2][3], int count)
{
	int index;

	/* (a bake not yet begun takes the world as it is when it begins) */
	if (!boxes || count <= 0 || bake.state == LT2_BAKE_NONE || bake.state == LT2_BAKE_WAITING ||
		(bake.state == LT2_BAKE_STARTING && !bake.list_mode))
		return;
	/* (kept until the bake under way is whole: then baked again, the
	texels in them alone) */
	for (index = 0; index < count; index++)
	{
		if (bake.boxes_count >= LT2_BAKE_BOXES)
		{
			bake.boxes_all = 1;
			break;
		}
		memcpy(bake.boxes[bake.boxes_count++], boxes[index], sizeof(bake.boxes[0]));
	}
}

/* ---------- the replay's views of lt2 (xgpu_vulkan_lt2.h's) */

static struct
{
	struct xgpu_vulkan_image *light, *vis, *direct, *still;
	struct xgpu_vulkan_image *inputs, *materials[3];
} lt2_view;

void xgpu_vulkan_lt2_view_keep(const struct xgpu_vulkan_lt2_frame *frame, struct xgpu_vulkan_image *light)
{
	lt2_view.light = light;
	lt2_view.vis = frame->vis;
	lt2_view.direct = frame->direct;
	lt2_view.still = frame->still;
	lt2_view.inputs = frame->inputs;
	memcpy(lt2_view.materials, frame->materials, sizeof(lt2_view.materials));
}

/* Read only on a replay request. The guide index is one-based, zero
means no keyed material. Normals are octahedral snorm16 pairs, with
ray distance in the third component of the face view. */
static int lt2_material_view(int which, float **values, uint32_t *width, uint32_t *height)
{
	struct xgpu_vulkan_image *image;
	uint32_t *words = NULL;
	uint16_t *halves = NULL;
	size_t i, count;

	if (which > 8 || xgpu_vulkan_lt2_pt_native_gbuffer())
		return 0;
	image = which >= 6 ? lt2_view.materials[which - 6] :
		which == 5 ? lt2_view.inputs : xgpu_vulkan_lt_guides_image();
	if (!image)
		return 0;
	*width = xgpu_vulkan_image_description(image)->width;
	*height = xgpu_vulkan_image_description(image)->height;
	count = (size_t)*width * *height;
	if (which < 6)
	{
		if (xgpu_vulkan_read_words(image, 0, &words) != 1)
			return 0;
	}
	else if (xgpu_vulkan_image_description(image)->format == XGPU_VULKAN_FORMAT_RGBA16F)
	{
		if (xgpu_vulkan_read_halves(image, 0, &halves) != 1)
			return 0;
	}
	else
	{
		int format = xgpu_vulkan_image_description(image)->format;

		if (format != XGPU_VULKAN_FORMAT_RGB10A2 && format != XGPU_VULKAN_FORMAT_RGBA8 &&
			format != XGPU_VULKAN_FORMAT_R11G11B10F)
			return 0;
		words = malloc(count * sizeof(*words));
		if (!words || !xgpu_vulkan_read_pixels(image, 0, words, *width * 4, 0))
		{
			free(words);
			return 0;
		}
	}
	*values = calloc(count, 4 * sizeof(float));
	if (*values)
		for (i = 0; i < count; i++)
		{
			float *out = *values + i * 4;

			if (halves)
			{
				int j;
				for (j = 0; j < 4; j++)
					out[j] = lt2_bake_half(halves[i * 4 + j]);
			}
			else if (which >= 6)
			{
				int format = xgpu_vulkan_image_description(image)->format;
				uint32_t v = words[i];

				if (format == XGPU_VULKAN_FORMAT_R11G11B10F)
				{
					/* Same exponent as half, without sign, 6/6/5 fraction bits. */
					out[0] = lt2_bake_half((v & 2047u) << 4);
					out[1] = lt2_bake_half(((v >> 11) & 2047u) << 4);
					out[2] = lt2_bake_half((v >> 22) << 5);
				}
				else
				{
					int bits = format == XGPU_VULKAN_FORMAT_RGBA8 ? 8 : 10;
					uint32_t mask = (1u << bits) - 1u;
					int j;

					for (j = 0; j < 3; j++)
						out[j] = (float)((v >> (bits * j)) & mask) / mask;
					out[3] = (float)(v >> (bits * 3)) / (0xffffffffu >> (bits * 3));
				}
			}
			else if (which == 3)
			{
				uint32_t key = words[i * 4 + 2], y = words[i * 4 + 1];
				float mask = (float)(y & 1023u) / 1023.0f;

				if (key & 0x8000u)
				{
					out[0] = (float)(key & 0x3fffu);
					out[1] = (float)((key >> 16) & 255u) / 255.0f;
					out[2] = (y & (1u << 30)) ? mask * mask : -1.0f;
				}
			}
			else
			{
				out[0] = (float)(int16_t)words[i * 4] / 32767.0f;
				out[1] = (float)(int16_t)(words[i * 4] >> 16) / 32767.0f;
				if (which == 5)
					memcpy(out + 2, words + i * 4 + 2, sizeof(float));
			}
		}
	free(words);
	free(halves);
	return *values != NULL;
}

int xgpu_vulkan_lt2_view_read(int which, float **values, uint32_t *width, uint32_t *height)
{
	float *light = NULL;
	uint16_t *light_halves = NULL;
	uint32_t *vis = NULL;
	uint16_t *direct = NULL, *still = NULL;
	uint32_t w, h, x, y, light_width;
	int light_is_half = 0;
	int ok = 0;

	*values = NULL;
	if (which >= 3)
		return lt2_material_view(which, values, width, height);
	if (!lt2_view.light || !lt2_view.vis)
		return 0;
	w = xgpu_vulkan_image_description(lt2_view.vis)->width;
	h = xgpu_vulkan_image_description(lt2_view.vis)->height;
	light_width = xgpu_vulkan_image_description(lt2_view.light)->width;
	if (light_width < 2u * w || xgpu_vulkan_image_description(lt2_view.light)->height < h)
		return 0;
	light_is_half = xgpu_vulkan_image_description(lt2_view.light)->format == XGPU_VULKAN_FORMAT_RGBA16F;
	/* (the lanes' images at the vis's size, else left out) */
	if (lt2_view.direct && (xgpu_vulkan_image_description(lt2_view.direct)->width != w ||
		xgpu_vulkan_image_description(lt2_view.direct)->height != h))
		lt2_view.direct = NULL;
	if (lt2_view.still && (xgpu_vulkan_image_description(lt2_view.still)->width != w ||
		xgpu_vulkan_image_description(lt2_view.still)->height != h))
		lt2_view.still = NULL;
	if (which != 1 ? (light_is_half ? xgpu_vulkan_read_halves(lt2_view.light, 0, &light_halves) != 1 :
		xgpu_vulkan_read_floats(lt2_view.light, 0, &light) != 1) :
		xgpu_vulkan_read_words(lt2_view.vis, 0, &vis) != 1 ||
		(lt2_view.direct && xgpu_vulkan_read_halves(lt2_view.direct, 0, &direct) != 1) ||
		(lt2_view.still && xgpu_vulkan_read_halves(lt2_view.still, 0, &still) != 1))
		goto done;
	*values = malloc((size_t)w * h * 4 * sizeof(float));
	if (!*values)
		goto done;
	for (y = 0; y < h; y++)
		for (x = 0; x < w; x++)
		{
			size_t at = (size_t)y * w + x;
			float *out = *values + at * 4;

			/* (0 the left half, the diffuse light; 2 the right, the reflections) */
			if (which != 1)
			{
				size_t src = ((size_t)y * light_width + (which == 2 ? w : 0) + x) * 4;

				if (light_is_half)
				{
					out[0] = lt2_bake_half(light_halves[src + 0]);
					out[1] = lt2_bake_half(light_halves[src + 1]);
					out[2] = lt2_bake_half(light_halves[src + 2]);
				}
				else
					memcpy(out, light + src, 3 * sizeof(float));
				out[3] = 1.0f;
				continue;
			}
			out[0] = vis[at * 4] == LT2_VIS_NONE ? (float)LT2_VIS_KIND_NONE : (float)(vis[at * 4 + 3] >> 24);
			out[1] = direct ? lt2_bake_half(direct[at * 4 + 3]) : 0.0f;
			out[2] = still && lt2_bake_half(still[at * 4 + 3]) > 0.0f ? 1.0f : 0.0f;
			out[3] = 0.0f;
		}
	*width = w;
	*height = h;
	ok = 1;
done:
	if (!ok)
	{
		free(*values);
		*values = NULL;
	}
	free(light);
	free(light_halves);
	free(vis);
	free(direct);
	free(still);
	return ok;
}
