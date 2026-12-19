/*
HALO_LINUX_SOURCE_FIXUPS.H

The port's functions that the game's sources call, declared for them.
*/

#ifndef __HALO_LINUX_SOURCE_FIXUPS_H
#define __HALO_LINUX_SOURCE_FIXUPS_H

/* map-independent loading presentation (port/linux/src/sdl_platform.c) */
void halo_loading_begin(void);
void halo_loading_art(void);
int halo_loading_owned(void);
void halo_loading_progress(float progress);
void halo_loading_retire(void);
void halo_loading_end(void);
void halo_loading_ready(void);

/* opt-in map loading timestamps (port/linux/src/sdl_platform.c) */
int halo_load_trace_enabled(void);
void halo_load_trace(char const *phase, char const *detail);
/* each pass of the main loop ended: its long frames traced */
void halo_load_trace_frame(void);
/* Preparation batches release texture cache pages only after a complete
draw and after the render owner has consumed their bytes. */
void halo_gpu_preparation_checkpoint_set(unsigned long bytes, void (*checkpoint)(void *const *textures));
void halo_gpu_preparation_loaded(unsigned long bytes);
/* a map's preparation's journal (port/linux/src/d3d8_device.c), recorded and
played back (port/linux/game/render_prepared.c): the texture cache's
bitmaps, as the journal keeps them */
struct halo_gpu_journal_bitmaps
{
	/* a texture the cache holds: nonzero, and its bitmap's tag and index */
	int (*identify)(void const *texture, unsigned long *tag_index, unsigned long *bitmap_index);
	/* the bitmap's texture, loaded (waited for); NULL if there is none */
	void *(*load)(unsigned long tag_index, unsigned long bitmap_index);
	/* display.panini's pass played back: nonzero where it is on now, the
	projection (as halo_screen_panini's) given where the record's is none
	(made with it off) */
	int (*panini)(float projection[8]);
	/* a bitmap's tag index as the record keeps it (identify's and the
	cache's loads'), which load takes back; NULL: as it is */
	unsigned long (*keep)(unsigned long tag_index);
	/* the bitmap's texture's read begun, not waited for (a record played
	back reads its bitmaps ahead of the draws that wait for them): the
	bytes a read was begun for, 0 if it holds it already (kept for the
	draws now) or none was begun; NULL: none read ahead */
	unsigned long (*prefetch)(unsigned long tag_index, unsigned long bitmap_index);
	/* the material maps a model's part with this bitmap its base map is
	drawn with now (HALO_GPU_JOURNAL_NORMAL_MAP, _ORM_MAP: the mods' or the
	MCC import's, mod_materials.c), whatever the record was made with: a
	record's model draw is played again with them (journal_play), as a
	walk would draw it now; NULL: none */
	unsigned long (*material_maps)(unsigned long tag_index);
};
#define HALO_GPU_JOURNAL_NORMAL_MAP 1ul
#define HALO_GPU_JOURNAL_ORM_MAP 2ul
/* recorded from now on (the preparation begun) */
void halo_gpu_journal_record(struct halo_gpu_journal_bitmaps const *bitmaps);
/* (the texture cache's: a bitmap it began loading) */
void halo_gpu_journal_texture(unsigned int tag_index, unsigned int bitmap_index);
/* no longer recorded: the words (malloc's), their count and the objects
it could not keep (none for a journal to keep), or NULL; freed with
halo_gpu_journal_free */
unsigned int *halo_gpu_journal_take(unsigned int *count, unsigned int *unknown);
void halo_gpu_journal_free(unsigned int *words);
/* the journal's form (what a record of it is kept for) */
unsigned int halo_gpu_journal_form(void);
/* played back, in a preparation begun: 1, or 0 if the words are malformed;
the objects not found */
int halo_gpu_journal_replay(unsigned int const *words, unsigned int count,
	struct halo_gpu_journal_bitmaps const *bitmaps, unsigned int *unknown);
/* the words played next are a structure's not loaded now: a draw whose
vertices are not there reads a few from memory a draw played before read
(on); off, and what was read forgotten, before a record's first words */
void halo_gpu_journal_elsewhere(int on);
/* Discard measured listener motion at camera cuts and lifecycle boundaries
(source/sound/sound_manager.c). NONE resets every local listener. */
void sound_listener_motion_reset(short local_player_index);

/* MCC weapon-deletion notification (port/linux/game/mcc_first_person.inl). */
void mcc_first_person_weapon_deleted(long weapon_index);

/* frames between the 30 Hz ticks (port/linux/game/render_interpolation.c);
the platform layer reads the display.interpolation setting */
struct observer_result;
struct render_camera;
struct real_matrix4x3;
union real_point3d;
union real_vector3d;
union real_rgb_color;
int halo_interpolation_enabled(void);
float game_time_get_tick_fraction(void);
float game_time_get_step_age(void);
void render_interpolation_tick(void);
void render_interpolation_reset(void);
void render_interpolation_frame_begin(void);
void render_interpolation_frame_end(void);
float render_interpolation_fraction(void);
struct real_matrix4x3 *render_interpolation_object_node_matrices(long object_index);
void render_interpolation_object_point(long object_index, union real_point3d *point);
/* a model's bounding sphere's centre where the frame draws the model, if it
is an object's own (render_interpolation.c) */
void render_interpolation_model_centre(long unique_identifier, union real_point3d const *centre,
	union real_point3d *drawn);
/* an object's origin and a unit's camera where a frame draws them, not
mixed of the tick's state and the frame's (render_interpolation.c) */
void render_interpolation_object_origin(long object_index, union real_point3d *origin);
void render_interpolation_unit_camera_position(long unit_index, union real_point3d *position);
/* where the last frame drew a local player's view from, if it drew one */
unsigned char render_interpolation_drawn_view_position(short local_player_index, union real_point3d *position);
/* how long ago this frame's time was read: what the frame draws from now is
carried on by it (source/main/main.c) */
float main_frame_lead_seconds(void);
/* debug.network_test_view: a local player's view as a frame takes it to draw (port/linux/game/network_test.c) */
void network_test_view_drawn(short local_player_index, union real_point3d const *position,
	union real_vector3d const *forward);
/* debug.network_test_elevator's frames (port/linux/game/network_test.c) */
void network_test_elevator_frame(void);
/* a widget's shape (an antenna's chain, a cloth flag's grid), stepped in the
tick, drawn between the ticks hung from its marker as drawn */
void render_interpolation_shape_tick(unsigned long owner, long index, struct real_matrix4x3 const *anchor,
	short count, union real_point3d const *points);
void render_interpolation_shape_forget(unsigned long owner, long index);
unsigned char render_interpolation_shape(unsigned long owner, long index, struct real_matrix4x3 const *anchor,
	short count, union real_point3d *drawn);
float const *render_interpolation_object_function_values(long object_index);
union real_rgb_color const *render_interpolation_object_change_colors(long object_index);
float render_interpolation_unit_camouflage(long unit_index, float *super_amount);
struct observer_result const *render_interpolation_camera(short local_player_index,
	struct observer_result const *observer);
/* the local player's own view (and first-person weapon) was drawn last from
the newest step, not a tick behind (display.direct_camera) */
unsigned char render_interpolation_view_newest(short local_player_index);
/* the local player's own flashlight in the first person on foot, when no
first-person weapon carries it: along the view drawn, from where the body
has it (render_interpolation.c) */
unsigned char render_interpolation_view_flashlight(long unit_index, union real_point3d *position,
	union real_vector3d *forward, union real_vector3d *up);
/* the first-person weapons' animations advanced (first_person_weapons.c,
in the tick), and how far the frame is past that, in ticks: -1 for a view
drawn between the ticks (render_interpolation.c) */
void render_interpolation_first_person_updated(void);
float render_interpolation_first_person_phase(short local_player_index);
/* ... and how far the step running now ends past it, the same way (0 to 1),
for a state changed in it (first_person_weapon_start_interpolation) */
float render_interpolation_first_person_step_phase(void);
/* ... and a Spartan link feed's weapon (first_person_weapons.c's feeds'
slots), sampled at the frame's time as the player's own view drawn from
the newest step is (render_interpolation_first_person_phase): -1 with the
frames' interpolation off */
float render_interpolation_first_person_feed_phase(void);
void render_interpolation_first_person(short local_player_index, struct real_matrix4x3 *node_matrices,
	short node_count, struct render_camera const *camera);
float render_interpolation_game_time_sec(long ticks);
float render_interpolation_ticks_behind(void);
float render_interpolation_ticks_left(long ticks_left);
struct new_particle_data;
unsigned char render_interpolation_particle_later(struct new_particle_data const *data, long object_index,
	short node_index, float fraction);
void render_interpolation_particles_due(void);
void render_interpolation_object_deleted(long object_index);
void render_interpolation_ghosts_draw(void);

/* whether the map being loaded, by the name it was loaded by, is a
downloaded one, whose scripts may call and set less: one map sharing
downloaded, or one game.downloaded_maps names (port/linux/game/map_share.c) */
int map_share_map_downloaded(char const *map_name);

/* an IP address as the log may show it: a public one as a tag of the run's,
never whole (port/linux/src/log_address.c, log_address.h) */
const char *log_address(const unsigned char *bytes, int length, int port, char *text, int size);

/* the port's menus' screen for one of ui.map's, by name, else the name
(port/linux/game/menu_tags.c) */
char const *pc_menus_screen(char const *name);
/* every failed assertion and warning counted by its place, with how many
times it has failed; then, once it is logged, under debug.fatal_asserts a
failed assertion ends the run (port/linux/game/assert_report.c; cseries.c) */
unsigned long assert_report_failed(char const *information, char const *file, long line, unsigned char fatal);
void assert_report_logged(char const *information, char const *file, long line, unsigned char fatal);
void assert_report_counts(unsigned long *failed, unsigned long *warned);
/* debug.fixed_step: a game of this machine alone runs a tick a frame
(port/linux/src/port_config.c; game_time.c, main.c) */
int halo_fixed_step(void);
/* debug.network_forms_before, read once (port/linux/src/port_config.c;
network_distributed.c, network_objects.c, network_substeps.c) */
int halo_network_forms_before(void);
/* debug.fresh_memory_fill: the byte (0x00, 0xAA) the allocators fill what
they give out uncleared with, or -1 for the game's own fill
(port/linux/src/port_config.c; debug_memory.c, xbox_memory.c, xbox_kernel.c) */
int halo_fresh_memory_fill(void);
/* the frames' clock, with each frame's time fixed (debug.frame_time,
debug.fixed_step): whether, and the frames' time since the start in
milliseconds; and each frame's time, which main.c gives it
(port/linux/game/frames_clock.c) */
int frames_clock(unsigned long *milliseconds);
void frames_clock_frame(double seconds);
/* debug.trace, the scorecard's per-step log (port/linux/game/sim_trace.c):
each simulation step (the tick it ran, the sub-step's index in the tick and
the sub-steps a tick, 0 and 1 at 30 Hz: game_time.c after each tick, for
its last sub-step; the fast phase's trace slot for the others, sim_rate.h),
and what the steps do, each call made only while the trace is on
(SIM_TRACE), so that it costs nothing when it is off */
extern int sim_trace_on;
#define SIM_TRACE(call) do { if (sim_trace_on) { call; } } while (0)
void sim_trace_step(long tick, long micro_step, long steps_per_tick);
/* the sub-steps of this tick (port/linux/game/sim_rate.h) */
short sim_substep_count(void);
void sim_trace_projectile_new(long projectile_index);
void sim_trace_projectile_collision(long projectile_index, void const *point, void const *normal,
	float time_remaining, float fraction);
void sim_trace_projectile_detonate(long projectile_index);
void sim_trace_weapon_fire(long weapon_index, long owner_object_index, short trigger_index);
/* each frame drawn: the first local player's camera, and its first-person
weapon's nodes (first_person_weapons.c) */
void sim_trace_frame(short local_player_index, void const *camera_position, void const *camera_forward,
	void const *camera_up, void const *node_matrices, short node_count);
/* ... and the first local player's view as drawn, and what they ride as
drawn (main.c, as the frame takes the view: render_interpolation_camera) */
void sim_trace_view(short local_player_index, void const *observer_result);
/* debug.latency_log (port/linux/game/latency_log.c): the first local
player's input to the frame that shows it, each call made only while the
log is on (LATENCY_LOG): a weapon fired (weapons.c), each simulation step
(game_time.c), each frame drawn (main.c), a menu's taking a press
(ui_widget.c) and a rumble impulse to a local player (player_rumble.c) */
extern int latency_log_on;
#define LATENCY_LOG(call) do { if (latency_log_on) { call; } } while (0)
void latency_log_fire(long owner_object_index);
void latency_log_substep_begin(void);
void latency_log_substep_end(void);
void latency_log_frame_begin(void);
void latency_log_frame_rendered(void);
void latency_log_frame_presented(void);
void latency_log_menu_acted(void);
void latency_log_rumble_caused(short local_player_index, float duration_seconds);
/* the Custom Edition tag cache window, or NULL unless the
game.custom_edition setting reserved it (port/linux/src/xbox_memory.c) */
void *halo_custom_edition_tag_cache(void);
/* the computer's memory in bytes, or 0 when the system does not say
(port/linux/src/xbox_memory.c) */
unsigned long long platform_memory_bytes(void);
/* gives the memory of the pages of a part of an XPhysicalAlloc block back to
the system, which reads as zeros (port/linux/src/xbox_memory.c) */
void platform_contiguous_discard(void *address, unsigned long size);
/* where Halo PC keeps the channels of the pixels a Custom Edition bitmap
just arrived at (an enum custom_edition_channel_order,
port/linux/game/cache_file_formats.h), which the renderer then samples in
this build's order; forgotten together when the map goes
(port/linux/src/xbox_textures.c) */
void halo_custom_edition_texels_channels(const void *texels, unsigned char channel_order);
void halo_custom_edition_texels_forget(void);
void halo_custom_edition_hud_meter(int active);
/* whether a Halo Custom Edition map's multiplayer vehicles are chosen by
their placements' spawn flags, as in retail Halo, and whether a vehicle
placement is placed in the running game
(port/linux/game/custom_edition_objects.c) */
struct scenario_object_datum;
unsigned char custom_edition_vehicles_by_placement(void);
unsigned char custom_edition_vehicle_placement_allowed(struct scenario_object_datum const *placement);

/* the width of the screen the game draws, 480 lines tall: the device's or
the display's shape, or 640 (port/linux/src/d3d8_device.c) */
long halo_screen_width(void);
/* the menus' widgets anchored to the screen's edges on a touchscreen's wide
screen (their port flags anchor_left, anchor_right and stretch): the
horizontal offset of one, how much wider a stretched one is drawn, and how
far left of the menus' 0 the screen's edge is; 0 elsewhere
(port/linux/game/menu_tags.c) */
short ui_widget_port_anchor_offset(long flags);
short ui_widget_port_stretch(long flags);
short ui_widget_port_anchor_extra(void);
/* whether the menus are laid out for a touchscreen (their "touch" platform:
the Android and iOS apps, or debug.touch_menus): their buttons then name no
controller's key (port/linux/game/menu_tags.c) */
int ui_widget_port_touch_menus(void);
/* the tall layout's footer on a touchscreen, raised above a phone's safe
area at the screen's foot: how far (0 elsewhere), and a widget's move up by
it (its port flag foot) as it is drawn (port/linux/game/menu_tags.c) */
short ui_widget_port_foot_lift(void);
short ui_widget_port_foot_offset(long flags);
/* the wide layout of the port's own screens (their widgets' wide attribute:
port/linux/game/menu_tags.c): the extra width past the menus' 640 a view
this wide lays them out in (to 16:9's), and a value's part of it; the
layout for a view; the extra width it is for; a widget's move and its
growth past its picture in it */
short ui_widget_port_wide_extra_of(long width);
short ui_widget_port_wide_scale(short value, short extra);
void ui_widget_port_wide_layout(long width);
short ui_widget_port_wide_extra(void);
short ui_widget_port_wide_offset(long definition_index);
short ui_widget_port_wide_stretch(long definition_index);
/* the width past 16:9's the menu engine's widgets laid out past it (a look's
past: port/linux/game/menu_tags.c) are laid out for now, half of it each
side, and a past attribute's value's part of a width past 16:9 */
short ui_widget_port_past_extra(void);
short ui_widget_port_past_scale(short value, short past);
/* whether a widget's picture keeps its ends at the widget's width (its port
flag keep_ends) */
unsigned char ui_widget_port_keep_ends(long flags);
/* whether the desktop's mouse wheel steps a widget, a row its own left and
right step through, sideways (its port flag wheel_sideways) */
unsigned char ui_widget_port_wheel_sideways(long flags);
/* the screen's pixels to the Xbox's one (port/linux/src/d3d8_device.c) */
float halo_screen_scale(void);
/* active-camouflage object datum handle active during rasterizer_active_camouflage_draw
(0 outside; encoded into draw uniforms so the Vulkan host can substitute the canonical
posed refined RT skinned mesh instead of Halo's low-poly stock VB: port/linux/src/d3d8_device.c) */
void halo_camo_object_key(unsigned long key);
/* the number of the last visibility test ended (D3DDevice_EndVisibilityTest;
0: none), which D3DDevice_GetVisibilityTestResult gives as the time stamp
of the test a slot's count is of (port/linux/src/d3d8_device.c) */
unsigned long d3d8_visibility_test_number(void);
/* a visibility test of slot index counted by rays from eye to width x
height points (corner + across x i + down x j) through the ray-traced
scene, in place of a test's draws (xgpu_backend_visibility_rays): numbered
as a test that ends is (d3d8_visibility_test_number); FALSE where it cannot
be (no renderer, no ray queries) (port/linux/src/d3d8_device.c) */
int d3d8_visibility_rays(unsigned long index, float const eye[3], float const corner[3], float const across[3],
	float const down[3], unsigned long width, unsigned long height);
/* whether the light-transport pass lights the frame (display.ray_traced_
lighting with ray queries: port/linux/game/lt_lights.c) */
int lt_lights_pass_on(void);
int world_rt_source_effects_extract(float const eye[3], float const forward[3], float const up[3]);
/* the viewport's depth range (D3DVIEWPORT8's MinZ and MaxZ), the rest of
it kept, and the range it had in previous (NULL: not wanted): a range in
the last step before 1 draws behind everything drawn, still clipped at the
far plane (port/linux/src/d3d8_device.c) */
void d3d8_viewport_depth_range(float minimum, float maximum, float previous[2]);
/* the rectangle of the viewport that the draws from now on can change
pixels in (left, top, right, bottom, in the viewport's pixels from its left
and top; none of it, if the right is not past the left or the bottom past
the top), to which they are scissored where the backend gains by it; NULL:
the whole viewport, as before (port/linux/src/d3d8_device.c, "the draws'
bounds"; from port/linux/game/draw_bounds.c) */
void halo_draw_bounds(const float *rectangle);
/* the stage samples a region of its texture as a texture of the region's
alone, addressed by its border beyond it (D3DTADDRESS_BORDER, whatever the
stage's address modes): region its width and height, then its left and top,
in the texture's coordinates (0 to 1); NULL: the whole texture, as the
stage's address modes have it (port/linux/src/d3d8_device.c) */
void d3d8_texture_region(unsigned long stage, const float *region);
/* the viewport's rectangle of the colour target cleared, the rest of the
target of no use from now on; and whether the renderer gains by it: a pass
then costs by the part of the target it covers (port/linux/src/d3d8_device.c) */
int d3d8_clears_alone(void);
void d3d8_clear_viewport_alone(unsigned long color);
/* the indexed draws that follow (until 0) keep the last's state but their
vertices and indices: the caller sets nothing else between them, and each
is drawn with the last's pipeline, textures and constants as they were
prepared (port/linux/src/d3d8_device.c: the shadows' receivers) */
void d3d8_draw_state_kept(int kept);
/* an immediate-mode draw (Begin, the vertices, End) of vertices kept packed:
the registers of written alone, in register order, four floats each
(port/linux/src/d3d8_device.c: the decals) */
void d3d8_draw_immediate_packed(int primitive, unsigned long written, const float *vertices,
	unsigned long count);
/* the renderer's number for a render target's surface, another whenever its
pixels are made anew (0: none): what a caller keeps in it from frame to
frame is gone once it changes (port/linux/src/d3d8_device.c) */
unsigned long d3d8_target_identity(void *surface);
/* takes up a new width between frames (F11); returns the width */
long halo_screen_commit(void);
/* the shadow maps' pixels for each of their 128 texels each way, a power of
two (display.shadow_resolution) */
long halo_shadow_map_scale(void);
/* how many times a model's size in the 480-line screen's pixels to measure
it at (display.model_detail, source/models/models.c): level nonzero, to
choose its level of detail, otherwise whether it is drawn */
float halo_model_detail_scale(int level);
/* whether display.model_detail is "stock" (port/linux/src/d3d8_gl.c), for
each permutation's level (port/linux/game/model_detail.c) */
int halo_model_detail_stock(void);
/* distance scale for grass/pebble detail objects (port/linux/src/d3d8_device.c):
2.5 on desktop with enhanced graphics or ray-traced lighting, 1.0 otherwise */
float halo_detail_object_fade_scale(void);
/* a meter's value as drawn on the object it is drawn on: a weapon's meter
that shows its charge shows its heat when that is more, the plasma pistol's
gauge (port/linux/game/weapon_gauge.c) */
float weapon_gauge_meter_value(long object_index, short value_source, float meter_value);
/* while TRUE, drawing shifts right to center 640-column layouts */
void halo_screen_ui_offset(unsigned char centered);
long halo_screen_ui_offset_current(void);
/* names a model lighting vertex program, whose draws can be lit for each
pixel (port/linux/src/d3d8_device.c, display.per_pixel_lighting) */
void halo_vertex_shader_lighting(unsigned long handle);
/* Preserve draw state around loading-screen pipeline preparation. */
void halo_gpu_draw_preserved(void (*draw)(void *), void *data);
/* display.anti_aliasing's pass over a window's 3D view, before the HUD and
menus (source/render/render.c): the window's bounds on the screen */
void halo_screen_anti_alias(short x0, short y0, short x1, short y1);
/* display.panini's pass over a window's 3D view, after its anti-aliasing and
before the HUD (port/linux/game/panini.c): the window's bounds on the
screen, and the projection: d, s, the middle's magnification, 0, and the
rectilinear view's tangents at its left, right, top and bottom */
/* (projection NULL: the setting off, the pass journaled alone for a map's
preparation's record) */
void halo_screen_panini(short x0, short y0, short x1, short y1, const float projection[8]);
/* display.render_scale: a window's 3D view begun, drawn at the render
scale where it is the screen's own (eligible), and ended (drawn: its bounds
on the screen; 0 none): after its tone map, anti-aliasing and Panini pass,
stretched into the display's targets, where the HUD and menus are drawn
(port/linux/src/d3d8_device.c) */
void halo_screen_view_begin(int eligible);
void halo_screen_view_end(int drawn, short x0, short y0, short x1, short y1);
/* the enhanced dynamic lights (display.dynamic_lights) */
#include "halo_dynamic_lights.h"

/* the model the game's draws are of from now on (port/linux/src/d3d8_device.c):
its bounding sphere (the tick's), its middle as the frame draws it, the
middle's distance from the camera, whether it is a first-person model; a
NULL centre or no radius: not known (no model, or one without a sphere).
Nonzero if no enhanced dynamic light reaches it: it is drawn as with no
light, and the game gives it no point lights */
int halo_model_bounds(const float centre[3], const float drawn[3], float radius, float distance, int first_person);
/* display.hdr's tone map of a window's 3D view, before its anti-aliasing
(source/render/render.c), and what the game's renderer tells it of its
draws (port/linux/src/d3d8_device.c, xgpu_hdr.h): the category drawing now
(rasterizer.h's _rasterizer_profile_*, -1 none: rasterizer_profile_begin and
_end), and what the code drawing knows of them (HALO_HDR_KIND_*, 0 none) */
void halo_screen_tone_map(short x0, short y0, short x1, short y1);
void halo_hdr_category(int category);
/* debug.pass_times: the draws from now on timed as the port's own category
(HALO_TIMING_*, past rasterizer.h's _rasterizer_profile_*), or with -1 as
halo_hdr_category's again: for the backend's timing alone, what is drawn
and display.hdr's categories the same (port/linux/src/d3d8_device.c) */
enum
{
	/* the shadow atlas's chain of passes (rasterizer_xbox_shadows.c) */
	HALO_TIMING_SHADOW_BLUR = 29,
	/* the sky drawn for the ray-traced lighting's sky light alone, not to
	the screen (halo_sky_light_only) */
	HALO_TIMING_SKY_LIGHT = 30,
};
void halo_timing_category(int category);
/* (display.ray_traced_lighting) the sky's draws from now on (on) are for
the light pass's sky map alone: sent as HALO_TIMING_SKY_LIGHT, which the
backend draws into the sky's capture and never to the screen
(render_sky.c, where the view sees no sky; port/linux/src/d3d8_device.c) */
void halo_sky_light_only(int on);
/* 4K procedural atmospheric sky planets & moons (port/linux/game/sky_planets.c,
port/linux/src/d3d8_device.c): query fitted params for a sky shader and bind
them into draw_material[0..7] around its draw (NULL to clear) */
int sky_planets_shader_params(const void *shader, float out_params[8]);
void halo_sky_planet_draw(const float params[8]);
void halo_decal_blood_draw(int sprite_seed);
/* (display.ray_traced_lighting) the sky render_sky draws for the light
pass's sky light where the view sees none (lt_lights.c: the level's sky,
the one its light list's suns are of), NONE where none is (the pass off,
no sky) */
short lt_lights_sky_for_light(void);
void halo_hdr_draw_kind(int kind);
/* display.rt_reflections (port/linux/src/d3d8_device.c, xgpu.h's
XGPU_RT_REFLECTION_*): the draws from now on, where their texture 3 is the
reflection's cube map, trace it: HALO_RT_REFLECTION_STRUCTURE (the level's
reflection pass), _MODEL (a model's shader), _MIRROR (the level's glass),
_WATER (the level's water), _GLASS (glass with the ray-traced lighting, the
level's and an object's: its own mirror ray, traced from its surface),
_REFRACTION (the level's water's refraction pass with the ray-traced
lighting, rasterizer_xbox_water.c: the screen under it, bent by its
ripples), or _NONE (as drawn). Nothing changes with the setting off */
enum
{
	HALO_RT_REFLECTION_NONE = 0,
	HALO_RT_REFLECTION_STRUCTURE = 1,
	HALO_RT_REFLECTION_MODEL = 2,
	HALO_RT_REFLECTION_MIRROR = 3,
	HALO_RT_REFLECTION_WATER = 4,
	HALO_RT_REFLECTION_GLASS = 5,
	HALO_RT_REFLECTION_REFRACTION = 6,
};
void halo_rt_reflection(int reflection);
/* the game's small targets sized for the Xbox's 640x480 screen, at the
display's detail (port/linux/src/d3d8_device.c): the scale of one `side`
units across (the display's pixels for each of the 480 lines; 1 at
640x480); the targets the game draws into from now on at that scale (0:
the Xbox's); and the screen sampled from now on averaged, all the pixels a
smaller target's texel covers blended (the sun glow's copy) */
float halo_target_detail_scale(int side);
void halo_target_detail(int side);
void halo_target_averaged(int averaged);
/* the back buffer's pixels for each of the screen's units, across and down */
void halo_screen_scale_axes(float scale[2]);
/* ... and the draws from now on the HUD's and menus' again, after a view of
the world's drawn among them (port/linux/game/menu_spartan.c) */
void halo_hdr_interface(void);
/* debug.render_marks: what the draws that follow belong to, for the
inspector's replay (port/linux/game/render_marks.c) */
#include "render_marks.h"
/* the display's peak and SDR white, as the backend says them, as text
(Video Setup's DISPLAY PEAK row: its value, "800 NITS"; words, its panel's
words); 0 where no renderer draws HDR (port/linux/src/d3d8_device.c) */
int halo_hdr_display_text(int words, char *text, unsigned int size);
/* the frame is drawn in HDR now (display.hdr and the display: Settings'
COLOR DEPTH dimmed; port/linux/src/d3d8_device.c) */
int halo_hdr_drawn(void);
/* display.soft_particles (port/linux/src/d3d8_device.c): the effect shader's
group drawn from now on can be soft against the scene's depth on a flat
screen (rasterizer_xbox_transparent_geometry.c; 0 after it), and whether the
renderer draws it so (Settings' SOFT PARTICLES row shown) */
void halo_effect_soft(int soft);
int halo_soft_effects_drawn(void);
/* the renderer draws display.contact_shadows (d3d8_device.c: Vulkan's) */
int halo_contact_shadows_drawn(void);
/* display.temporal_aa "fsr": the renderer upscales with AMD FSR (port/linux/src/d3d8_device.c) */
int halo_temporal_upscale_drawn(void);
/* display.temporal_aa "fsr": AMD FSR 4 is available on this AMD GPU (port/linux/src/d3d8_device.c) */
int halo_temporal_fsr4_drawn(void);
/* display.temporal_aa "dlss": the renderer upscales with NVIDIA DLSS (its
module beside the game, an NVIDIA GPU: port/linux/src/d3d8_device.c) */
int halo_temporal_dlss_drawn(void);
/* display.frame_generation "dlss": the renderer generates frames with NVIDIA
DLSS Frame Generation (port/linux/src/d3d8_device.c) */
int halo_frame_generation_dlss_drawn(void);
/* the GPU an NVIDIA one on Vulkan, where the DLSS add-on could run
(port/linux/src/dlss_addon.c offers its download) */
int halo_dlss_gpu(void);
int halo_temporal_metalfx_drawn(void);
/* port: the renderer has ray queries (port/linux/src/d3d8_device.c; world_ao.h) */
int halo_world_ao_ray_queries(void);
/* port: whether the ray-traced lighting would be on with these choices
(port/linux/game/lt_lights.h) */
int lt_lights_pass_chosen(int lighting, int enhanced);
#ifndef HALO_HDR_KIND_NONE
#define HALO_HDR_KIND_NONE 0
#define HALO_HDR_KIND_FIRST_PERSON 1
#define HALO_HDR_KIND_NUMERIC 2
#define HALO_HDR_KIND_METER 4
#define HALO_HDR_KIND_SPECULAR 8
#define HALO_HDR_KIND_HUD_GLOW 16
#define HALO_HDR_KIND_LIGHT 32
#define HALO_HDR_KIND_SELF_ILLUMINATION 64
#define HALO_HDR_KIND_SELF_ILLUMINATION_STAGES(stages) ((stages) << 8)
#define HALO_HDR_KIND_EMITTER 128
#define HALO_HDR_KIND_EMITTER_FIRST_PERSON (1 << 16)
#define HALO_HDR_KIND_LIT (1 << 17)
#endif
/* a run whose frames nobody sees (debug.null_renderer, a dedicated server,
no display: port/linux/src/d3d8_device.c): main.c draws none, and paces its
frames to the game's clock (port/linux/game/unseen_frames.c) */
int halo_frames_unseen(void);
void unseen_frame_wait(void);
/* (... receive, not NULL, reading the datagrams that come meanwhile) */
void unseen_frame_wait_receiving(int (*receive)(long milliseconds));
/* network.client_timeout_seconds, in milliseconds (port/linux/src/port_config.c) */
unsigned long network_client_timeout_milliseconds(void);
/* with GOAT H1's menus (display.goat_menus), a held stick's repeats in the
menus and a held D-pad's on the screens ui_widget.c draws: the first after
input.menu_repeat_delay (150 to 2000 ms), the rest input.menu_repeat_speed
a second apart (2 to 30), each kept in its range, and 1; without them 0
and both 0, the stock repeats being the caller's own
(port/linux/src/port_config.c) */
int menu_repeat_milliseconds(unsigned long *first, unsigned long *every);
/* a co-op level won: the level the host asked for after it (Host Controls),
at its difficulty, else campaign_next, at the game's (difficulty NONE)
(port/linux/game/network_host_game.c) */
char const *network_host_game_cooperative_won(char const *campaign_next, short *difficulty);
/* the game halted on a fatal error, its report offered at the next start
as a crash's (port/linux/src/report.c: main.c) */
void report_session_halted(char const *reason);
/* a dedicated server (halo --server: port/linux/src/server_mode.c,
port/linux/game/server_director.c; docs/dedicated_server.md): whether this
run is one; its start, before the game's (shell_xbox.c); its frames' pace
(main.c); the game's fatal error ended with (main.c); and the console's
output, which it logs and captures for its commands' replies (terminal.c) */
int halo_server_mode(void);
/* the ray-traced lighting's bake behind a map load's loading screen
(port/linux/game/lt2_bake_hold.c, main.c): after the level's picture is
drawn, whether the screen holds (no halo_loading_ready then); the seconds
the game's clock runs this frame (none while it holds a game of this
machine alone); whether it holds */
int lt2_bake_hold_frame(void);
float lt2_bake_hold_seconds(float seconds);
int lt2_bake_hold_active(void);
/* (scenario.c: a BSP switched to mid-level, which waits for its bake) */
void lt2_bake_hold_bsp_switched(void);
void server_mode_start(void);
void server_mode_pace_frame(void);
void server_mode_pace_frame_receiving(int (*receive)(long milliseconds));
void server_fatal(char const *text);
void server_console_output(const char *text);
/* ... whether debug.txt's lines go to the standard error too
(server.log_debug_echo: errors.c) */
int halo_server_debug_echo(void);
/* ... the level its rotation plays next, NULL if none (game_engine.c) */
char const *server_director_first_level(void);
/* the caches cleared at the start, where Settings' CLEAR CACHES asked for
it (port/linux/src/game_caches.c: shell_xbox.c) */
void game_caches_start(void);
/* the cache slots' sources (port/linux/src/xbox_files.c): the size and
modification time of the map file a slot was copied from, and the name,
checksum and length of the map its whole copy holds, kept beside it once
the copy is on the disk, so that a slot whose map file has been replaced,
or that is not a whole copy of the map its header names, is not used
(cache_files_windows.c) */
void cache_slot_source_load(short slot);
void cache_slot_source_record(short slot, const char *map_path, const char *name, unsigned long checksum,
	unsigned long file_length);
void cache_slot_source_forget(short slot);
int cache_slot_source_matches(short slot, const char *map_path, const char *name, unsigned long checksum,
	unsigned long file_length);
/* ... the folder of this copy of the game's slots, z:\ or, while another
copy holds that, a z:\cache-N\ of its own (with its backslash) */
const char *cache_slot_folder(void);
/* ... whether it is z:\, the cache kept (else a few slots of its own, and
no copies ahead) */
int cache_slot_folder_keeps_cache(void);
/* what was written to a file is on the disk (xbox_files.c) */
int __stdcall FlushFileBuffers(void *file);
/* ... and when a slot's map was last played (seconds; 0: never, copied
by the menus' pictures' pass or ahead), kept with it: the cache's least
useful map is given up first for room (cache_files_windows.c) */
void cache_slot_source_played(short slot);
unsigned long cache_slot_source_played_time(short slot);
/* the cache files' budget (port/linux/src/map_cache.c): what they may take
of the disk, from the bytes they take now and the least they need; and a
copy's decompression buffers of its own (NULL: none) */
unsigned long long map_cache_budget(unsigned long long cache_bytes, unsigned long long least);
void *map_cache_copy_buffer(long size);
/* stock maps unpacked into cache slots off the game's thread, on a few
workers (port/linux/src/map_unpack.c): one map file into one slot file,
whole as the precache writes it, its source marked last (1 whole, 0 not);
a slot's unpack queued (the paths Xbox paths), a finished one taken (each
once), one waited for, and the workers' number */
int map_unpack_slot(const char *map_path, const char *slot_path, long copy_size, char *name, unsigned long *checksum,
	unsigned long *file_length, volatile int *stop, volatile float *progress);
int map_unpack_queue(short slot, const char *map_xbox_path, const char *slot_xbox_path, long copy_size, int precache);
/* ... the game's own copy (precache): its status (0 going, 1 whole, -1
failed) and progress, asked to stop, and waited for and taken (1 whole) */
int map_unpack_status(short slot, float *progress);
void map_unpack_stop(short slot);
int map_unpack_take(short slot);
int map_unpack_take_finished(short *slot, int *succeeded);
void map_unpack_wait(short slot);
int map_unpack_worker_count(void);
/* the maps copied into the cache ahead (port/linux/game/map_cache_prefill.c):
once a frame (main_loop) */
void map_cache_prefill_update(void);
/* (port/linux/game/menu_pictures_render.c) the menus' pictures' pass runs */
int menu_pictures_preparing(void);
/* the deflection of a gamepad's stick (0 the left, 1 the right) read as
none, of 32767: its player's input.left_stick_dead_zone and
input.right_stick_dead_zone, else the game's own (port/linux/src/xinput_sdl.c) */
short halo_stick_dead_range(short gamepad, short stick);
/* the deflection of a gamepad's stick read as full, of 32767: 32767 (the
rim, the original's) less its player's input.left_stick_outer_dead_zone or
input.right_stick_outer_dead_zone (port/linux/src/xinput_sdl.c) */
short halo_stick_live_range(short gamepad, short stick);
/* a stick's dead range and live range, of 32767, from its settings'
percentages (input.left_stick_dead_zone and input.left_stick_outer_dead_zone,
or the right's): halo_stick_dead_range's and halo_stick_live_range's
(port/linux/src/xinput_sdl.c) */
void halo_stick_ranges(long percent, long outer, short *dead_range, short *live_range);
/* a local player's (0 to 3; -1 config.toml's) stick's dead zone setting as
the game takes it, in percent (below 0: the game's own): -2, STICK TEST, the
stick's tested dead zone; and the dead zone the Stick Test suggests for a
stick's drift at rest, of 32767 (port/linux/src/stick_dead_zone.inc,
xinput_sdl.c) */
long halo_stick_dead_zone_percent(int local_player, short stick, long setting);
long halo_stick_dead_zone_suggestion(long drift);
/* a port's controller's own stick (0 the left, 1 the right) as last read, as
XInput has it (up positive): never the keyboard's, the touch controls' or the
scripted player's, which its reading merges in; none without a controller
(port/linux/src/xinput_sdl.c) */
void halo_controller_stick(short port, short which, short *x, short *y);
/* the shape of a gamepad's look stick's dead zone: its player's
input.look_dead_zone_shape, Auto (the aim style's: round under Modern, each
direction's own under Classic), Axial or Round (port/linux/src/xinput_sdl.c) */
enum { HALO_LOOK_DEAD_ZONE_AUTO, HALO_LOOK_DEAD_ZONE_AXIAL, HALO_LOOK_DEAD_ZONE_ROUND };
int halo_look_dead_zone_shape(short gamepad);
/* whether a gamepad's look turns the other way side to side: its player's
input.invert_look_horizontal (port/linux/src/xinput_sdl.c) */
int halo_look_horizontal_inverted(short gamepad);
/* a gamepad's look stick's turn up and down times this: its player's
input.look_vertical_sensitivity, 1 the original's (port/linux/src/xinput_sdl.c) */
float halo_look_vertical_sensitivity(short gamepad);
/* a gamepad's look stick's turn zoomed in times this, on top of the zoom's
own slowing: its player's input.stick_zoom_sensitivity, 1 the original's
(port/linux/src/xinput_sdl.c) */
float halo_stick_zoom_sensitivity(short gamepad);
/* a gamepad's motors' strength, in percent (0 to 100): its player's
input.rumble_strength, 100 the game's own (port/linux/src/xinput_sdl.c) */
unsigned long halo_rumble_strength(short gamepad);
/* whether a local player's controller aims as Modern does (input.aim_style,
the player's own), and Modern's acceleration angle, as its tangent, and the
push that accelerates, or -1 for the game's own (source/game/player_control.c) */
int player_control_aim_modern(short local_player_index, float *acceleration_tangent, float *acceleration_threshold);
/* ... and whether a controller's right stick is the flick stick
(input.flick_stick) */
int halo_linux_flick_stick(void);
/* whether a key, a mouse button or a finger went down since it was last
asked, which skips a Bink movie as a controller's button does
(port/linux/src/sdl_platform.c; source/bink/bink_playback.c) */
int platform_movie_skip_pressed(void);
/* the player's move and look as the game read them, for the input trace
(port/linux/src/input_trace.c): a frame's, or a sub-step's */
void input_trace_player(int controller, int substep, float forward, float strafe, float yaw, float pitch);
/* ... and the look stick's acceleration a tick (source/game/player_control.c) */
void input_trace_aim(int controller, int modern, int accelerating, float acceleration_seconds);
/* the mouse in the menus (source/interface/ui_widget.c) */
#include "halo_ui_pointer.h"
/* the debug camera's mouse and keys (source/camera/director.c): whether the
middle button, R and F are held, and the wheel's notches since the last call
(port/linux/src/xinput_sdl.c) */
int halo_linux_debug_camera_input(int *middle, int *up, int *down, float *wheel);

/* replaces the file at to with the one at from, at once (a rename: on POSIX
rename(2), on Windows MoveFileEx's replace), both Xbox paths; FALSE if it
could not (port/linux/src/xbox_files.c) */
int platform_replace_file(const char *from, const char *to);

/* whether the ray-traced lighting's compose pass owns the current view's
opaque lighting (after world_ao_prepass_end, with HALO_PT_FAST_PATH != 0,
not during map preparation / journal / manifest / HALO_LT_MATERIAL_CHECK /
HALO_LT_SEND_COMPOSED), so redundant classic opaque structure and dynamic
light passes can be skipped before encoding D3D8 calls
(port/linux/src/d3d8_device.c) */
int halo_world_rt_compose_owned(void);
/* whether pure path tracing (HALO_PT=1) owns the current window's opaque
surface lighting (either during the single pre-pass walk or after it), so
opaque-only objects' classic 2001 Xbox CPU lighting in render_objects.c is
unused by material_draw.frag and compose.frag (port/linux/src/d3d8_device.c) */
int halo_world_rt_pt_opaque_lit(void);
/* whether Mode 2 VisBuf PT owns primary opaque world models (rt.meshes[] via
lt2_visbuf) for the current primary window, so redundant opaque D3D8 MODELS
submission can be evicted while preserving active-camo, transparent/decal
parts, modifier shields, mirrors, Photo Mode, and first-person weapons
(port/linux/src/d3d8_device.c; kill-switch HALO_PT_SKIP_D3D8_MODELS=0) */
int halo_world_rt_pt_skip_d3d8_models(void);
/* whether Mode 2 VisBuf PT owns primary opaque BSP structure visibility
(lt2_visbuf) for the current primary window, so redundant D3D8
structure_render_materials() submission can be evicted at the guest
(port/linux/src/d3d8_device.c; kill-switch HALO_PT_COLLAPSE_D3D8=0) */
int halo_world_rt_pt_skip_d3d8_bsp(void);
/* whether pure PT physical water optics (lt2_pt_water_under.comp +
lt2_pt_ser_water.rgen) own underwater Snell refraction and far-horizon
atmospheric extinction for the current primary window, so redundant legacy
D3D8 water_fog_beyond_world and water_refraction passes can be evicted while
preserving water bumpmap ripples, Fresnel alpha mask, base tint, depth, and
HALO_RT_REFLECTION_WATER layer + composite (port/linux/src/d3d8_device.c;
kill-switch HALO_PT_SKIP_D3D8_WATER=0) */
int halo_world_rt_pt_skip_d3d8_water(void);
/* per-object toggle telling rasterizer_xbox_models.c to evict opaque D3D8
model part draws and defer bone/lighting constant uploads for a VisBuf-owned
world model while still submitting transparent parts, alpha-blended decals,
and active modifier shields (source/rasterizer/xbox/rasterizer_xbox_models.c) */
void rasterizer_models_pt_skip_opaque_set(int skip);
/* whether a model's modifier_shader (e.g. energy shield plasma) will actually
emit transparent geometry for the current animation function values
(source/rasterizer/xbox/rasterizer_xbox_models.c) */
int rasterizer_model_modifier_shader_active(void const *modifier_shader, float const *function_values);
/* whether a tagged BSP lightmap draw during the world_ao pre-pass walk will
be dropped by compose_left_out (its material draw supplies the pre-pass
inputs instead), so the lightmap draw's D3D8/shader setup can be skipped
early while keeping untagged shaders' twins intact
(port/linux/src/d3d8_device.c) */
int halo_world_rt_prepass_lightmap_skips(void const *shader, short permutation);
/* whether the single-walk world_ao pre-pass can skip the entire guest
structure_render_lightmaps() BSP walk because the material pass replaces
all BSP lightmap draws (port/linux/game/world_rt.c) */
int world_rt_skip_prepass_lightmaps(void);
/* passes the window's camera basis into world_ao before world_ao_prepass_begin
so the backend can run frustum-aware RT skinning ahead of Mode 0 G-buffer
rasterization (port/linux/game/world_ao.c) */
void world_ao_prepass_camera(float const camera[4][4]);
/* whether the current fog-screen pass needs the environment BSP walk
(source/rasterizer/xbox/rasterizer_xbox_environment_fog.c): 0 skip (no active
fog screen, environment multipass off, or compose already received its ramp
draw), 1 full pass, 2 single-chunk probe for RT/PT compose */
int rasterizer_environment_fog_screen_draws_environment(void);
/* injects a circular expanding water impact ripple into the live RT water wake
ring buffer for projectile splashes and explosions near/in water
(port/linux/game/world_rt_game.c); render-only, no-op when RT wakes are off */
void halo_world_rt_water_impact(float x, float y, float z, float strength, float radius);
/* injects a procedural 3D volumetric explosion / shockwave into the live RT
blasts ring buffer for AOE detonations on land, air, and water
(port/linux/game/world_rt_game.c); render-only */
void halo_world_rt_blast(float x, float y, float z, float cutoff_radius, float damage_upper,
	char const *effect_name, char const *damage_name);
/* unified GPU 3D emissive & volumetric effects (port/linux/game/world_rt_game.c):
returns 1 when the given active light volume, contrail instance, or lightning widget
was cleanly emitted into LT2_BUFFER_VOL_EFFECTS this frame so its classic 2D billboard
/ ribbon / strip draw is skipped without double-drawing */
int halo_world_rt_vol_light_volume_replaced(long object_index, long light_volume_index);
int halo_world_rt_vol_contrail_replaced(long contrail_index, short instance_index);
int halo_world_rt_vol_lightning_replaced(long object_index, long widget_index);
/* read-only accessors for world_rt_game.c (source/objects/widgets/light_volumes.c, lightning.c) */
long light_volume_port_definition_index(long light_volume_index);
/* world-space path-traced PBR blood collector (source/rasterizer/xbox/rasterizer_xbox_decals.c):
reads live blood decals from global_decal_data + cached quad geometry into out_decals
(struct world_rt_blood_decal[maximum]) and marks classic 2D blood quads suppressed for this frame */
unsigned int rasterizer_decals_port_collect_blood_pbr(void *out_decals, unsigned int maximum, int enable);
int lightning_port_extract_arcs(
	long object_index,
	long widget_index,
	float (*out_p0)[3],
	float (*out_p1)[3],
	float *out_r0,
	float *out_r1,
	float (*out_color0)[4],
	float (*out_color1)[4],
	float *out_jitter,
	unsigned int *out_seed,
	int max_segments);
/* render-only ray/segment and area-of-effect impulses against settled or awake
ragdoll limbs (port/linux/game/ragdolls.c): wakes and kicks visible ragdolls
whose simulated pose has drifted from Halo's frozen death-animation hitboxes
without touching game state or network determinism */
void ragdolls_note_ray_hit(union real_point3d const *origin, union real_vector3d const *delta,
	float impulse, long source_object_index);
void ragdolls_note_area_blast(union real_point3d const *origin, float radius, float falloff_radius,
	float acceleration, long source_object_index);
/* zero-copy large RT mesh handoff (port/linux/src/d3d8_device.c,
xgpu_stream_encode.c): allocate an aligned buffer paired with the command
stream's aside free, and transfer ownership directly into the stream without
copying into the ring (id 0 discards/frees data without recording) */
void *halo_world_ao_mesh_alloc(unsigned long size);
void halo_world_ao_mesh_indexed_owned(unsigned long id, void *data, unsigned long size);

#endif
