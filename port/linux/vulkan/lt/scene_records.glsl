// SCENE_RECORDS.GLSL
//
// The ray-traced scene as one model the GPU and the backend share: instance -> mesh -> material -> lights, plus a
// per-frame change record (~/dev/rt2-scene-records.md). Included by the kernels (lt/*.glsl) and by the backend's C
// (xgpu_vulkan_rt.c, xgpu_vulkan_lt_lights.c), so it holds only what both languages read alike: #defines of word
// counts, word offsets and flag bits (unsigned literals), and, for C alone, the host's structs.
//
// Each field names its owner lane; a field another lane needs goes in under that lane's name. Words marked
// "reserved" are zero until their owner fills them; a reader takes zero as "not known" (never a guess).
//
// Records already in the hit table (xgpu_vulkan_rt.c's RT_HIT_*, xgpu_spirv.h's XGPU_SPIRV_RT_HIT_*), kept as they are:
//   mesh      4 words at RT_HIT_MESH + mesh * 4: corners' first word, attributes', triangles' materials (16-bit, two
//             a word, first low), opaque triangles' count (lt/material.glsl's mesh record)
//   material  16 words at HIT_MATERIALS + m * 16 (the approximate path, indirect.glsl)
//   eval      32 words at HIT_EVALS + m * 32 (class and bits, six texture slots into the one 1024-slot array, scales,
//             colours: xgpu_stream.h's struct xgpu_world_rt_material_eval); its frame 8 words at HIT_EVAL_FRAMES
//   colours   per built instance: first and count, then (material, self-illumination, change colour) entries
// New here, after the glows (RT_HIT_GLOWS' copies) and before the meshes' data (RT_HIT_DATA): below.
// Host-side alone (C): the light classes and the frame's change record (xgpu_vulkan_lt_lights.h's readers).

#ifndef SCENE_RECORDS_GLSL
#define SCENE_RECORDS_GLSL

// ---------- where the new records are in the hit table (words)
//
// They start at SCENE_RECORDS_AT: the backend's own place for them (xgpu_vulkan_rt.c's RT_HIT_SCENE, after the
// glows), which a C file that includes this defines first, and a kernel reads from a pass's uniform. Nothing here
// knows the regions before them or the number of scenes (xgpu_vulkan_rt.c's RT_SCENES, from xgpu_stream.h's
// XGPU_STREAM_FRAMES_IN_FLIGHT): the records of one copy come first, the instances' copies last, so the scene count
// is the C side's alone (SCENE_RECORDS_WORDS(copies)). Offsets from SCENE_RECORDS_AT:
//   SCENE_TEXTURE   per texture slot (one copy: they change only as a map loads)
//   SCENE_MESH      per mesh id (one copy, written as the mesh is made)
//   SCENE_INSTANCE  per built instance of each scene's copy, the copies one after another

// the most built instances a scene holds (game given instances <= XGPU_STREAM_WORLD_AO_INSTANCES_MAXIMUM plus
// instanced Layer 3 terrain clutter prototypes), texture slots (XGPU_WORLD_RT_TEXTURES) and meshes
// (XGPU_STREAM_WORLD_AO_MESHES): asserted by xgpu_vulkan_rt.c
#define SCENE_INSTANCES_MOST 8192u
#define SCENE_TEXTURE_SLOTS 1024u
#define SCENE_MESHES 4096u

// ---------- SCENE_TEXTURE: one a texture slot, 2 words at SCENE_TEXTURE_OFFSET + slot * SCENE_TEXTURE_WORDS
#define SCENE_TEXTURE_WORDS 2u
#define SCENE_TEXTURE_OFFSET 0u
// word 0: a lightmap page's size from its bitmap tag (width | height << 16; 0 not a lightmap page), known with the
// light pass on although its texels are never loaded (engine-still lane; the live bake's store density)
#define SCENE_TEXTURE_LIGHTMAP_SIZE 0u
// word 1: reserved (bindless lane)
#define SCENE_TEXTURE_RESERVED 1u

// ---------- SCENE_MESH: one a mesh id, 4 words at SCENE_MESH_OFFSET + mesh * SCENE_MESH_WORDS, beside the mesh's
// own 4-word record (RT_HIT_MESH), one copy (written as the mesh is made)
#define SCENE_MESH_WORDS 4u
#define SCENE_MESH_OFFSET (SCENE_TEXTURE_OFFSET + SCENE_TEXTURE_SLOTS * SCENE_TEXTURE_WORDS)
// word 0: the word of its triangles' BSP clusters in the hit table's data, 16 bits a triangle, two to a word (the
// first low, as the triangles' materials), 0xFFFF unknown; 0 none (gpu-feed lane: the structure is one instance
// spanning every cluster)
#define SCENE_MESH_CLUSTERS 0u
// word 1: total triangles in mesh (opaque + alpha)
#define SCENE_MESH_TRI_COUNT 1u
// word 2: object-space bounding sphere centre xy packed as packHalf2x16(vec2(centre.x, centre.y))
#define SCENE_MESH_BOUNDS_XY 2u
// word 3: object-space bounding sphere centre z and conservative radius packed as packHalf2x16(vec2(centre.z, radius))
#define SCENE_MESH_BOUNDS_ZR 3u

// ---------- SCENE_INSTANCE: one a built instance (rayQueryGet...InstanceIdEXT, the scene's built order), 16 words
// at SCENE_INSTANCE_OFFSET + copy * SCENE_INSTANCE_COPY + id * SCENE_INSTANCE_WORDS; the current copy's start a
// pass's uniform, as the colours' is. Immediately following the SCENE_INSTANCES_MOST current records inside each copy
// is SCENE_INSTANCE_PREV (16 words per built instance) holding previous-frame transform + skinned offset for motion
// vectors (offsets 0..15 of SCENE_INSTANCE are unchanged for 100% backwards compatibility).
#define SCENE_INSTANCE_WORDS 16u
#define SCENE_INSTANCE_PREV_WORDS 16u
#define SCENE_INSTANCE_CURR_WORDS (SCENE_INSTANCES_MOST * SCENE_INSTANCE_WORDS)
#define SCENE_INSTANCE_PREV_LOCAL_OFFSET SCENE_INSTANCE_CURR_WORDS
#define SCENE_INSTANCE_COPY (SCENE_INSTANCE_CURR_WORDS + SCENE_INSTANCES_MOST * SCENE_INSTANCE_PREV_WORDS)
#define SCENE_INSTANCE_OFFSET (SCENE_MESH_OFFSET + SCENE_MESHES * SCENE_MESH_WORDS)
// words 0-11: its object-to-world transform this frame, row-major 3x4, as given (bindless lane: the bounce's
// reorder carries an instance id instead of to_world)
#define SCENE_INSTANCE_TRANSFORM 0u
// word 12: its object's stable id: the game's datum handle (index | salt << 16) of the object it was made for (a held
// weapon's its own), 0xFFFFFFFF the structure, a first-person model, or not known (engine-still lane; the instance's
// custom index stays the owner, index + 1)
#define SCENE_INSTANCE_OBJECT 12u
// word 13: its flags (SCENE_INSTANCE_*_BIT)
#define SCENE_INSTANCE_FLAGS 13u
// word 14: its BSP cluster, an object's root's (gpu-feed lane; 0xFFFFFFFF not known; the structure's are per
// triangle: SCENE_MESH_CLUSTERS)
#define SCENE_INSTANCE_CLUSTER 14u
// word 15: a skinned object's posed vertices: their first word in the skinning's output plus 1 (xgpu_vulkan_rt.c's
// rt_skinned's out_at; lt/hit_skinned.glsl reads a hit's corners there), 0 any other instance (its mesh's own
// positions, normals and tangents in the hit table, which a skinned mesh's are at rest)
#define SCENE_INSTANCE_SKINNED 15u

// ---------- SCENE_INSTANCE_PREV: per-built-instance previous-frame motion history inside each scene copy at
// SCENE_INSTANCE_OFFSET + copy * SCENE_INSTANCE_COPY + SCENE_INSTANCE_PREV_LOCAL_OFFSET + id * SCENE_INSTANCE_PREV_WORDS.
// Previous-frame skinned vertices live in the double-buffered hit set SSBO at set 1, binding 3 (hit_skinned_prev)
// at offset (SCENE_INSTANCE_PREV_SKINNED - 1u).
// words 0-11: previous-frame object-to-world transform, row-major 3x4 (equals current transform on first frame)
#define SCENE_INSTANCE_PREV_TRANSFORM 0u
// word 12: previous-frame skinned output word offset plus 1 in hit_skinned_prev (set 1, binding 3), or 0 if rigid
#define SCENE_INSTANCE_PREV_SKINNED 12u
// word 13: previous-frame flags (bit 0: SCENE_INSTANCE_PREV_VALID_BIT; bits 16..31: rock_index + 1u when
// SCENE_INSTANCE_ROCK_BIT is set, 0 = none)
#define SCENE_INSTANCE_PREV_FLAGS 13u
// word 14: mesh id | (kind << 16), where kind is 0=structure, 1=model, 2=first_person, 3=glow/non-primary,
// 4=player_1p_legs
#define SCENE_INSTANCE_PREV_MESH_KIND 14u
// word 15: owner custom index, matching inputs.w
#define SCENE_INSTANCE_PREV_OWNER 15u
#define SCENE_INSTANCE_PREV_RESERVED0 SCENE_INSTANCE_PREV_MESH_KIND
#define SCENE_INSTANCE_PREV_RESERVED1 SCENE_INSTANCE_PREV_OWNER
// bit 0: instance matched a previous-frame entry by SCENE_INSTANCE_OBJECT (0 on first frame, where prev == curr)
#define SCENE_INSTANCE_PREV_VALID_BIT 1u
// bits 16..31 of SCENE_INSTANCE_PREV_FLAGS: rock_index + 1u when SCENE_INSTANCE_ROCK_BIT is set (0 = none)
#define SCENE_INSTANCE_PREV_ROCK_SHIFT 16u

// its flags:
// (engine-still) its nodes can never move, from the tags: structure; scenery, sound scenery or a light fixture with
// no animation graph, not named by the scripts, attached to nothing, its device groups (if any) changed by nothing.
// A hint: an instance seen to move is demoted (DEMOTED) for the rest of the map, so a wrong class costs speed, never
// a wrong picture
#define SCENE_INSTANCE_STILL_BIT 1u
// (engine-still) moved or new to the list in the change record the build of this copy saw (xgpu_vulkan_rt_changes:
// since the record before, once a submission); a copy is made only as something changed, so read it with the record
#define SCENE_INSTANCE_MOVED_BIT 2u
// (engine-still) classed STILL but seen to move: STILL no longer set, sticky for the map
#define SCENE_INSTANCE_DEMOTED_BIT 4u
// (gpu-feed) every triangle of its mesh is opaque (no alpha-tested or transparent material): committed by the RT
// cores in hardware, no candidate goes back to the shader
#define SCENE_INSTANCE_OPAQUE_BIT 8u
// Bits 4-15 of a GLOW mesh hold its original submitted instance index, the key to its current draw records.
#define SCENE_INSTANCE_GLOW_INDEX_SHIFT 4u
#define SCENE_INSTANCE_GLOW_INDEX_MASK 0xfffu
// (engine-still, bit 16) non-skinned rigid object safe for world-space SHaRC caching this frame
// (stationary since previous frame, or large non-rotating architectural machine translating slowly)
#define SCENE_INSTANCE_SHARC_BIT (1u << 16)
// (gpu-feed, bits 20-22) per-instance culling & rock-collar metadata:
// bit 20: mesh has at least one two-sided material
#define SCENE_INSTANCE_TWO_SIDED_BIT (1u << 20)
// bit 21: 3x3 object-to-world transform has negative determinant (mirrored winding)
#define SCENE_INSTANCE_NEG_DET_BIT   (1u << 21)
// bit 22: grounded rock scenery instance; upper 16 bits of SCENE_INSTANCE_PREV_FLAGS carry (rock_index + 1u)
#define SCENE_INSTANCE_ROCK_BIT      (1u << 22)
// (16-31 reserved for the owners above in this order: engine-still 16-19, gpu-feed 20-23,
// bindless 24-27)

// the words the records take for a number of scenes' copies (xgpu_vulkan_rt.c's RT_HIT_DATA after them)
#define SCENE_RECORDS_WORDS(copies) (SCENE_INSTANCE_OFFSET + (copies) * SCENE_INSTANCE_COPY)

// (where the includer has said where they start: absolute words)
#ifdef SCENE_RECORDS_AT
#define SCENE_TEXTURE_AT (SCENE_RECORDS_AT + SCENE_TEXTURE_OFFSET)
#define SCENE_MESH_AT (SCENE_RECORDS_AT + SCENE_MESH_OFFSET)
#define SCENE_INSTANCE_AT (SCENE_RECORDS_AT + SCENE_INSTANCE_OFFSET)
#endif

// ---------- a light's class and changes (engine-still lane): the light list's records' flags
// (xgpu_stream.h's struct xgpu_stream_lt_light.flags; lt_lights.h's game copy)
// (the game) its power, colour and place can never change, from its tags: a sun, a level emitter (radiosity power),
// a light of a STILL object attached with no scale or change-colour function and constant colour bounds, a light
// fixture in no device group and not named by the scripts
#define SCENE_LIGHT_STILL_FLAG (1u << 18)

// the backend's per-light change bits this frame (xgpu_vulkan_lt_lights.h's xgpu_vulkan_lt_light_changes),
// by the list's order, found by id against the window's last list
#define SCENE_LIGHT_NEW 1u        // its id was not in the last list
#define SCENE_LIGHT_POWER 2u      // its power or colour differs
#define SCENE_LIGHT_PLACE 4u      // its position, frame, cone or range differs
#define SCENE_LIGHT_STILL 8u      // STILL_FLAG given and never seen to change this map
#define SCENE_LIGHT_DEMOTED 16u       // STILL_FLAG given but seen to change: sticky for the map
#define SCENE_LIGHT_DEMOTED_PLACE 32u // STILL_FLAG given and its place, kind or gel changed: sticky for the map

#if !defined(GL_SPIRV) && !defined(VULKAN)
// ---------- C alone

#include <stdint.h>

// the frame's change record (engine-still lane), the backend's, after the frame's instances and light lists came:
// what changed since the last frame. Lists hold at most their MOST; more and *_all is set (treat as all changed)
#define SCENE_CHANGES_INSTANCES_MOST 4096u
#define SCENE_CHANGES_LIGHTS_MOST 1024u
struct scene_changes
{
	// the backend's frame it is for, and the light list's frame (the game's count of lists)
	uint64_t frame;
	uint32_t light_frame;
	// the instance list was given whole (a set change: every built id may be another object's)
	uint32_t instances_whole;
	// the given instances that moved (their index in the given list), count of them; all moved past MOST
	uint32_t moved_count, moved_all;
	uint32_t moved[SCENE_CHANGES_INSTANCES_MOST];
	// the light list's lights that changed (their index in the window's list) and the bits, count; all past MOST
	uint32_t lights_count, lights_all;
	uint32_t lights[SCENE_CHANGES_LIGHTS_MOST];
	uint32_t light_bits[SCENE_CHANGES_LIGHTS_MOST];
	// the level emitters' set came whole again (a new BSP: every emitter new)
	uint32_t emitters_new;
	// the lights in the list classed STILL and never demoted, of how many
	uint32_t lights_still, lights_total;
};
#endif

#endif
