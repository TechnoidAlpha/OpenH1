/*
XGPU_VULKAN_LT_LIGHTS.H

The light-transport pass's light list as the backend receives it
(xgpu_stream.h's LT_LIGHTS, from port/linux/game/lt_lights.c): kept, each
window's last, for the pass to read (xgpu_vulkan_lt_lights.c). No shading
here. Render thread alone.
*/

#ifndef __HALO_LINUX_XGPU_VULKAN_LT_LIGHTS_H
#define __HALO_LINUX_XGPU_VULKAN_LT_LIGHTS_H

#include "xgpu_stream.h"

/* the stream's LT_LIGHTS (host_render_stream.h's lt_lights), its count,
window and lights checked by the decoder */
void xgpu_vulkan_lt_lights_receive(void *context, const struct xgpu_stream_lt_lights *record);
/* the stream's LT_LEVEL_STARTED; and whether the lists are of the level as
it starts (its first tick run: 1 where the stream never said, a recording
of a build before it) */
void xgpu_vulkan_lt_level_started_receive(void *context, int started);
int xgpu_vulkan_lt_level_started(void);
/* the same for a list in the host's memory (count records for window, the
game's count of lists sent): the replay's light-list unit's (port/tools/
replay, HALO_LT_UNIT), which builds the list again from its inputs */
void xgpu_vulkan_lt_lights_take(const struct xgpu_stream_lt_light *lights, uint32_t count, int window, uint32_t frame);
/* a window's (0 to 3) last list: its lights (count of them; NULL none) and
the game's count of lists sent when it was */
const struct xgpu_stream_lt_light *xgpu_vulkan_lt_lights(int window, int *count, uint32_t *frame);
/* the window whose list came last (-1: none yet): the one the pre-pass
after it draws */
int xgpu_vulkan_lt_lights_window(void);
/* whether the game has the light-transport pass on (display.ray_traced_lighting):
a list received since its last window -1 (the pass turned off) */
int xgpu_vulkan_lt_lights_on(void);
/* everything received let go, as at the stream's start (a replay played
from its start again: xgpu_vulkan_lt_shaders_reload); between frames */
void xgpu_vulkan_lt_lights_reset(void);

/* the level's static light sources (port/linux/game/lt_emitters.c), the set
the lists last carried whole: each triangle its corners (wound to glow
toward their normal), its group's radiance (linear) and its group; count of
them, groups of groups, whether the set is solved from the lightmap (the
level lit live), and its number (a new one each time a set is whole); NULL
(0s) none. The set is every triangle the BSP has (the room grown to it):
XGPU_VULKAN_LT_EMITTERS_MAXIMUM is a sanity bound on a damaged stream's
count, not a cap */
#define XGPU_VULKAN_LT_EMITTERS_MAXIMUM (1 << 22)
struct xgpu_vulkan_lt_emitter
{
	float corners[9], radiance[3];
	int group;
};
const struct xgpu_vulkan_lt_emitter *xgpu_vulkan_lt_emitters(int *count, int *groups, int *solved, int *version);

/* a window's (0 to 3) last list's object lamps (port/linux/game/world_rt.c's
world_rt_lamps: an object's self-illuminated triangles where they glow,
this frame's place): each its corners (wound to glow toward their normal),
radiance (linear), its object's ray-traced owner and whether it glows
toward both sides (an additive part drawn from both), and its id (its index
among every lamp in the world, lt_lights_build.c's); count of them. lt2's
objects' glows (xgpu_vulkan_lt2_lights.c). Every lamp the list sent, the
room grown to it */
struct xgpu_vulkan_lt_object_lamp
{
	float corners[9], radiance[3];
	uint32_t owner, two_sided, additive, id;
};
const struct xgpu_vulkan_lt_object_lamp *xgpu_vulkan_lt_object_lamps(int window, int *count);

/* the BSP's still lights, every one whatever is in view (xgpu_stream.h's
XGPU_LT_LIGHT_STILL_SET and the records flagged XGPU_LT_LIGHT_SURVEYED:
port/linux/game/lt_lights.c's still survey), once the set is whole: count of
them, and its number (counted up each time a set is made whole); NULL, count
0, while it is not. *sent: whether the stream has sent such a set (a
recording made before them has none) */
const struct xgpu_stream_lt_light *xgpu_vulkan_lt_still_set(int *count, int *version, int *sent);

/* the window's last list's BSP default lighting (xgpu_stream.h's XGPU_LT
_LIGHT_DEFAULT_LIGHTING): its ambient, its two distant lights' colours and
the directions their light travels, as the tag stores them (display-encoded,
the lightmap's units); FALSE none */
int xgpu_vulkan_lt_default_lighting(int window, float ambient[3], float color[2][3], float direction[2][3]);

/* (#1699; lt/scene_records.glsl, ~/dev/rt2-scene-records.md) a window's (0 to
3) last list's changes against the list before it, one word a light in
xgpu_vulkan_lt_lights' order (count of them; NULL none): SCENE_LIGHT_NEW (its
id not in the list before), _POWER (its power, colour, kind or gel
changed), _PLACE (its position, frame, emitter, cone or range changed),
_STILL (the game classed it still, XGPU_LT_LIGHT_STILL, and it has not been
seen to change this map) or _DEMOTED (classed still, seen to change: sticky
for the map). Also the list's frame (the game's count of lists), and whether
the level's light sources' set was made whole again since the window's list
before (a new BSP's: every emitter new). Lights in the list before and not in
this one are gone. Render thread */
const uint32_t *xgpu_vulkan_lt_light_changes(int window, int *count, uint32_t *frame, uint32_t *emitters_new);
/* whether a window's light (its index in xgpu_vulkan_lt_lights' list) is
still: classed so and never seen to change */
int xgpu_vulkan_lt_light_still(int window, int index);
/* a map let go of (xgpu_vulkan_rt.c's): the lights demoted from still forgotten */
void xgpu_vulkan_lt_lights_forget(void);

#endif
