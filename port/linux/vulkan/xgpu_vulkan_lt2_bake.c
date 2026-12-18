/*
XGPU_VULKAN_LT2_BAKE.C

lt2, lane C (xgpu_vulkan_lt2.h, docs/lt2.md): the bake of the still world's
light on the structure's triangles, its disk cache, and the still image.

MODULE LAYOUT (3 files, single translation unit to preserve file-scope static state):
  - xgpu_vulkan_lt2_bake.c             Core orchestrator, shared state/settings/utilities,
                                       PT fast-path lifecycle, loading-screen hold, getters,
                                       and replay diagnostic views.
  - xgpu_vulkan_lt2_emitters.inc       Live Wavefront PT lighting & emitter pipeline (lamps,
                                       BSP/object glows & caches, volume spots, quad merge,
                                       SAOH Light BVH).
  - xgpu_vulkan_lt2_hybrid_legacy.inc  Legacy Hybrid static lightmap lattice baker, disk
                                       cache (.bin), slice scheduler, anchor passes & still draw.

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


/* ---------- shared kernel-code hashing and cache folder */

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

/* ---------- live wavefront PT lighting & emitter pipeline */
#include "xgpu_vulkan_lt2_emitters.inc"

/* ---------- legacy Hybrid static lightmap lattice baker & disk cache */
#include "xgpu_vulkan_lt2_hybrid_legacy.inc"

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
