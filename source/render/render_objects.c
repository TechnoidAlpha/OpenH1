/*
RENDER_OBJECTS.C

symbols in this file:
0017A740 00a0:
	_object_get_render_bounding_sphere (0000)
0017A7E0 0040:
	_render_objects_initialize (0000)
0017A820 0010:
	_render_objects_initialize_for_new_map (0000)
0017A830 0020:
	_render_objects_dispose_from_old_map (0000)
0017A850 0010:
	_render_objects_dispose (0000)
0017A860 0070:
	_code_0017a860 (0000)
0017A8D0 00b0:
	_code_0017a8d0 (0000)
0017A980 0060:
	_code_0017a980 (0000)
0017A9E0 0480:
	_code_0017a9e0 (0000)
0017AE60 00a0:
	_code_0017ae60 (0000)
0017AF00 00d0:
	_code_0017af00 (0000)
0017AFD0 00b0:
	_code_0017afd0 (0000)
0017B080 0100:
	_code_0017b080 (0000)
0017B180 0060:
	_code_0017b180 (0000)
0017B1E0 02d0:
	_code_0017b1e0 (0000)
0017B4B0 0320:
	_code_0017b4b0 (0000)
0017B7D0 0130:
	_code_0017b7d0 (0000)
0017B900 0050:
	_object_get_cached_render_lighting (0000)
0017B950 0270:
	_code_0017b950 (0000)
0017BBC0 0030:
	_code_0017bbc0 (0000)
0017BBF0 00c0:
	_render_objects (0000)
0017BCB0 0070:
	_render_object_shadows (0000)
0029FEB0 0016:
	??_C@_0BG@FKOKPMPP@render_object_shadows?$AA@ (0000)
0029FEC8 000f:
	??_C@_0P@LMDLJPAO@render_objects?$AA@ (0000)
0029FED8 001c:
	??_C@_0BM@HFAFBIOC@cached_object_render_states?$AA@ (0000)
0029FEF4 0027:
	??_C@_0CH@NBGGJMPB@c?3?2halo?2SOURCE?2render?2render_obj@ (0000)
0029FF1C 001c:
	??_C@_0BM@GFBNGBOK@cached?5object?5render?5states?$AA@ (0000)
0029FF38 0023:
	??_C@_0CD@FKDHABCL@MAXIMUM_RENDERED_OBJECTS?5exceede@ (0000)
0029FF5C 000c:
	??_C@_0M@EIIDIBKF@inactive?5?$CFs?$AA@ (0000)
0029FF68 0022:
	??_C@_0CC@IDEANNOJ@?$CD?$CD?$CD?5ERROR?5invalid?5modifier?5shade@ (0000)
0029FF8C 000f:
	??_C@_0P@POPICHFJ@data?9?$DOlighting?$AA@ (0000)
0029FF9C 0014:
	??_C@_0BE@MCONOJLA@parent_model_effect?$AA@ (0000)
0029FFB0 0091:
	??_C@_0JB@OHAJFPFN@state?9?$DOlighting?4point_light_indi@ (0000)
002A0044 002f:
	??_C@_0CP@MCHIMIAE@state?9?$DOdesired_lighting?4distant_@ (0000)
002A0074 0004:
	__real@4111745c (0000)
002A0078 0004:
	__real@3e428f5c (0000)
0030D588 0bf8:
	_render_shadows (0000)
004C0078 047e:
	_bss_004c0078 (0000)
	_debug_inactive_objects (047c)
*/

/* ---------- headers */

#include "cseries.h"
#include "cseries/errors.h"
#include "cseries/profile.h"
#include "memory/data.h"
#include "math/real_math.h"
#include "bitmaps/bitmaps.h"
#include "render/render.h"
#include "motion_vectors.h" /* port: port/linux/game/motion_vectors.c */
#include "camera/camera_scripting.h"
#include "editor/editor_stubs.h"
#include "rasterizer/rasterizer.h"
#include "render/render_cameras_internal.h"
#include "render/render_debug.h"
#include "objects/objects.h"
#include "objects/object_definitions.h"
#include "objects/object_lights.h"
#include "objects/object_lights_rendering.h"
#include "objects/widgets/widgets.h"
#include "units/units.h"
#include "models/model_definitions.h"
#include "models/models.h"
#include "shaders/shader_definitions.h"
#include "shaders/shaders.h"
#include "game/game.h"
#include "game/players.h"
#include "main/main.h"
#include "interface/first_person_weapons.h"
#include "camera/director.h"
#include "cutscene/cinematics.h"
#include "tag_files/tag_files.h"
#include "saved games/game_state.h"
#include "scenario/scenario.h" /* port: global_structure_bsp_get for PT opaque lighting skip */
#include "structures/structure_bsp_definitions.h" /* port: struct structure_bsp lightmaps check */
#include "rasterizer/rasterizer_console_vars.h"
#include "rasterizer/rasterizer_model_types.h"
#include "panini.h" /* port: port/linux/game/panini.c */
#include "world_ao.h" /* port: port/linux/game/world_ao.c */
#include "rt_shadows.h" /* port: port/linux/game/rt_shadows.c */
#include "contact_shadows.h" /* port: port/linux/game/contact_shadows.c */
#include "lt_lights.h" /* port: port/linux/game/lt_lights.c */
#include "royale_cinema.h" /* port: port/linux/game/royale_cinema.c */
#include "ragdolls.h" /* port: display.ragdolls (port/linux/game/ragdolls.c) */
#include "render_enumerate.h" /* port: render_enumerating (port/linux/game/render_enumerate.h) */
#include "render_marks.h" /* port: render_marks_on (port/linux/include/render_marks.h) */

/* (GOAT H1: rt_export.c's, when it is linked) */
extern void rt_export_note_self_illumination(long unique_identifier, void const *shader,
	real_rgb_color const *color, real_rgb_color const *change_color) __attribute__((weak));
/* port: port/linux/game/overshield_effect.c */
real const *overshield_effect_values(long unit_index, real const *values, boolean arms);

/* ---------- constants */

enum
{
	/* the native builds' larger render state cache (halo_port_capacity.h) */
	MAXIMUM_CACHED_OBJECT_RENDER_STATES = HALO_PORT_MAXIMUM_CACHED_OBJECT_RENDER_STATES,
	NUMBER_OF_SHADOW_VOLUME_PLANES = 6,
	MAXIMUM_OBJECT_RENDER_STATE_AGE = 1000,
	OBJECT_RENDER_STATE_LARGE_INTERVAL = 3,
	OBJECT_RENDER_STATE_SMALL_INTERVAL = 10,
};

enum
{
	_render_model_effect_type_none = 0,
	_render_model_effect_type_active_camouflage,
	_render_model_effect_type_modifier,
};

enum
{
	_render_model_shadow_bit = 1,
	_render_model_no_planar_fog_bit,
};

enum
{
	_render_objects_shader_type_transparent_plasma = 10,
	_render_objects_cortana_model_node_list_checksum = 124371095,
	PT_FAST_PROJECTILES_MASK = 63,
};

enum
{
	_render_planar_fog_mode_normal = 1,
};

#define OBJECT_RENDER_STATE_LARGE_PIXELS 400.f
#define OBJECT_RENDER_STATE_SMALL_PIXELS 100.f

#define OBJECT_SHADOW_MINIMUM_PIXELS 30.f
#define OBJECT_SHADOW_MINIMUM_DARKNESS 0.19f

#define OBJECT_LIGHTING_MAXIMUM_COLOR_DELTA 0.03f
#define OBJECT_LIGHTING_MAXIMUM_SHADOW_VECTOR_DELTA 0.012f

/* ---------- macros */

#define object_render_state_get(index) \
	((struct object_render_state *)datum_get(cached_object_render_states, (index)))

/* ---------- structures */

struct object_render_data
{
	long object_index;
	struct render_lighting *lighting;
	boolean shadow;
	boolean no_planar_fog;
	word pad;
	real_matrix4x3 shadow_matrix;
	real shadow_bounding_radius;
	long unused44;
};

struct object_render_state
{
	struct datum_header header;
	long object_index;
	long refresh_frame_index;
	long render_scene_index;
	long render_frame_index;
	struct render_lighting lighting;
	struct render_lighting desired_lighting;
	real level_of_detail_pixels;
};

struct render_object_globals
{
	short rendered_object_count;
	word pad;
	long rendered_object_indices[MAXIMUM_RENDERED_OBJECTS];
};

typedef char render_model_effect_size_assert[
	sizeof(struct render_model_effect) == 0x28 ? 1 : -1];
typedef char object_render_data_size_assert[
	sizeof(struct object_render_data) == 0x48 ? 1 : -1];
typedef char object_render_state_size_assert[
	sizeof(struct object_render_state) == 0x100 ? 1 : -1];
/* the native builds render up to MAXIMUM_RENDERED_OBJECTS (objects.h) */
typedef char render_object_globals_size_assert[
	sizeof(struct render_object_globals) == 4 + MAXIMUM_RENDERED_OBJECTS * sizeof(long) ? 1 : -1];

/* ---------- prototypes */

static boolean object_is_first_person_camera(
	long object_index);
static void find_rendered_objects(
	void);
static real object_get_level_of_detail_pixels(
	long object_index);
static void render_object_list(
	struct object_render_data *data,
	struct render_model_effect const *parent_model_effect,
	long object_index);
static void interpolate_real_rgb_color(
	union real_rgb_color *color,
	union real_rgb_color const *desired_color,
	real maximum_delta);
static void interpolate_real_argb_color(
	union real_argb_color *color,
	union real_argb_color const *desired_color,
	real maximum_delta);
static void interpolate_normal(
	real_vector3d *normal,
	real_vector3d const *desired_normal,
	real maximum_delta);
static boolean render_object_shadow_begin(
	struct object_render_data *data,
	real level_of_detail);
static void shadow_volume_plane_pair(
	real_vector3d const *normal,
	real_point3d const *point,
	real_plane3d *plane,
	real_plane3d *opposite_plane);
static void render_object_shadow_end(
	struct object_render_data *data);
/* port: the shadow atlas's casters, whose receivers wait for every
caster's (render_object_shadows) */
static void render_object_shadow_defer(
	struct object_render_data *data,
	short region);
static struct
{
	real_matrix4x3 shadow_matrix;
	real shadow_bounding_radius;
	short region;
} deferred_shadows[RASTERIZER_SHADOW_ATLAS_REGIONS];
static short deferred_shadow_count = 0;
static void object_render_state_refresh(
	long render_state_index,
	long object_index,
	real level_of_detail_pixels,
	boolean rebuild);
static long object_get_cached_render_state(
	long object_index,
	real level_of_detail_pixels);
static void render_object(
	struct object_render_data *data);
static void process_rendered_objects(
	struct object_render_data *data);
/* port: display.shadows "ray_traced" (port/linux/game/rt_shadows.c), and
display.contact_shadows (contact: port/linux/game/contact_shadows.c) */
static void render_object_rt_shadows(
	boolean contact);

short structure_visibility_find_objects(
	long *object_indices,
	short maximum_object_count,
	long (*get_first_object_function)(long *reference_index, short cluster_index),
	long (*get_next_object_function)(long *reference_index),
	void (*get_bounding_sphere_function)(long object_index, real_point3d *center, real *radius),
	boolean (*unmarked_function)(long object_index),
	boolean (*mark_function)(long object_index));

extern boolean debug_objects;
extern boolean debug_object_lights; /* port: object_lights.c */
extern struct render_lighting const default_object_lighting; /* port: object_lights.c */
extern short debug_rasterizer_light_count;

#ifdef HALO_VR
/* port/linux/game/vr_cabin.c */
boolean vr_cabin_hides_model(long object_index);
void vr_cabin_draw(long object_index, long model_index, real_matrix4x3 const *node_matrices,
	real_rgb_color const *change_colors, real const *function_values, struct render_lighting const *lighting,
	struct render_model_effect const *model_effect);
#endif

/* ---------- globals */

boolean render_shadows = TRUE;

static struct profile_section render_objects_section =
	{ "render_objects", NONE, TRUE };
static struct profile_section render_object_shadows_section =
	{ "render_object_shadows", NONE, TRUE };

struct data_array *cached_object_render_states;

static struct render_object_globals render_object_globals = { 0 };

boolean debug_inactive_objects = FALSE;

static boolean reported_rendered_object_overflow = FALSE;
/* port: display.ambient_occlusion "world"'s pre-pass found the window's
objects (render_world_ao_prepass): its draw of them, below, finds them no
second time */
static boolean rendered_objects_found_early = FALSE;
/* port: TRUE while process_rendered_objects draws opaque objects under pure
PT (HALO_PT=1) on a lit-live map whose compose ignores model_still_light */
static boolean render_objects_pt_opaque_lit = FALSE;
/* port: TRUE while process_rendered_objects runs under Mode 2 VisBuf PT so
opaque world models already rasterized from rt.meshes[] skip redundant D3D8
MODELS submission (Wave 16A; kill-switch HALO_PT_SKIP_D3D8_MODELS=0) */
static boolean render_objects_pt_visbuf_skip_opaque = FALSE;
/* port: Wave 73D - neutral lighting supplied to Pure PT objects whose active
draws never read classic CPU lighting (or are lit by the live RT/PT 3D light
grid on the GPU), plus a small table of recently drawn PT-fast projectiles so
render_objects_port_last_lighting() still serves deletion ghosts cleanly */
static struct render_lighting render_objects_pt_neutral_lighting;
static boolean render_objects_pt_neutral_lighting_valid = FALSE;
static long render_objects_pt_fast_projectiles[PT_FAST_PROJECTILES_MASK + 1];

static void render_objects_pt_fast_projectiles_reset(
	void)
{
	short index;

	for (index = 0; index <= PT_FAST_PROJECTILES_MASK; index++)
	{
		render_objects_pt_fast_projectiles[index] = NONE;
	}

	return;
}

static void render_objects_pt_neutral_lighting_prepare(
	struct structure_bsp const *bsp)
{
	if (bsp &&
		bsp->default_lighting.ambient_color.red != 0.0f &&
		bsp->default_lighting.distant_light_count >= 0 &&
		bsp->default_lighting.distant_light_count <= MAXIMUM_RENDERED_DISTANT_LIGHTS)
	{
		render_objects_pt_neutral_lighting = bsp->default_lighting;
	}
	else
	{
		render_objects_pt_neutral_lighting = default_object_lighting;
	}
	render_objects_pt_neutral_lighting.point_light_count = 0;
	render_objects_pt_neutral_lighting.point_light_indices[0] = 0;
	render_objects_pt_neutral_lighting.point_light_indices[1] = 0;
	render_objects_pt_neutral_lighting.own_lights_low = 0;
	render_objects_pt_neutral_lighting.own_lights_high = 0;
	render_objects_pt_neutral_lighting_valid = TRUE;

	return;
}

/* port: whether an object hierarchy requires classic CPU struct render_lighting
(5-ray BSP probe + O(N_objects * N_lights) dynamic light search) under pure PT:
- Widgets needing lighting (CTF flags), Cortana self-occluding transparency,
  active camouflage, and non-plasma custom modifier shaders always keep classic
  lighting.
- Plasma modifier shaders (_shader_type_transparent_plasma: shield hit flashes
  and overshields) use vsh 15 and overwrite c[-84..-76], reading zero fields of
  render_lighting; model-less projectiles (bullets, plasma bolts, pellets) never
  call render_model() or record deletion ghosts.
- Under Mode 2 VisBuf PT (render_objects_pt_visbuf_skip_opaque: primary window,
  non-mirrored, RT scene and volumetric light grid live, not Classic/VR/Photo
  Mode), opaque model parts are shaded by VisBuf PT, unlit transparents (AR ammo
  counter, compass, shield lights, plasma gauges, needler glow) read zero
  lighting constants, and lit transparents / alpha-blended model decals are lit
  directly by the live RT/PT 3D volumetric light grid (lt_light_combiners and
  lt_forward_add), so combat bots, weapons, vehicles, and projectiles skip the
  CPU lighting thrash while preserving local first-person legs, camo, flags, and
  Cortana intact. */
static boolean object_tree_needs_classic_lighting(
	long object_index)
{
	while (object_index != NONE)
	{
		struct object_datum *object = object_get(object_index);
		struct object_definition *definition = object_definition_get(object->definition_index);

		if (widgets_need_lighting(object->object.first_widget_index))
			return TRUE;
		if (object->object.type == _object_type_projectile &&
			!render_objects_pt_visbuf_skip_opaque &&
			definition->object.model.index != NONE)
			return TRUE;
		if (!TEST_FLAG(object->object.flags, _object_invisible_bit))
		{
			if (object_is_first_person_camera(object_index))
				return TRUE;
			if (definition->object.modifier_shader.index != NONE)
			{
				struct shader const *mod_shader = shader_definition_get(
					definition->object.modifier_shader.index);

				if (mod_shader &&
					mod_shader->base.type != _render_objects_shader_type_transparent_plasma)
				{
					real const *fn_values = render_interpolation_object_function_values(object_index);
					real const *mod_values = TEST_FLAG(_object_mask_unit, object->object.type) ?
						overshield_effect_values(object_index, fn_values, FALSE) :
						fn_values;

					if (rasterizer_model_modifier_shader_active(mod_shader, mod_values))
						return TRUE;
				}
			}
			if (TEST_FLAG(definition->object.flags, _object_transparency_self_occludes_bit))
				return TRUE;
			if (TEST_FLAG(_object_mask_unit, object->object.type))
			{
				real super_amount;

				if (render_interpolation_unit_camouflage(object_index, &super_amount) > 0.f)
					return TRUE;
			}
			if (definition->object.model.index != NONE)
			{
				if (render_objects_pt_visbuf_skip_opaque)
				{
					struct model const *model = model_definition_get(definition->object.model.index);

					if (!model ||
						model->node_list_checksum == _render_objects_cortana_model_node_list_checksum)
						return TRUE;
				}
				else if (model_needs_classic_lighting(definition->object.model.index))
				{
					return TRUE;
				}
			}
		}
		if (object->object.first_child_object_index != NONE &&
			object_tree_needs_classic_lighting(object->object.first_child_object_index))
			return TRUE;
		object_index = object->object.next_object_index;
	}

	return FALSE;
}

/* ---------- public code */

void render_objects_initialize(
	void)
{
	cached_object_render_states = game_state_data_new(
		"cached object render states",
		MAXIMUM_CACHED_OBJECT_RENDER_STATES,
		sizeof(struct object_render_state));
	match_assert("c:\\halo\\SOURCE\\render\\render_objects.c", 125, cached_object_render_states);

	return;
}

void render_objects_initialize_for_new_map(
	void)
{
	data_make_valid(cached_object_render_states);
	render_objects_pt_fast_projectiles_reset();
	render_objects_pt_neutral_lighting_valid = FALSE;

	return;
}

void render_objects_dispose_from_old_map(
	void)
{
	if (cached_object_render_states && cached_object_render_states->valid)
	{
		data_make_invalid(cached_object_render_states);
	}
	render_objects_pt_fast_projectiles_reset();
	render_objects_pt_neutral_lighting_valid = FALSE;

	return;
}

void render_objects_dispose(
	void)
{
	cached_object_render_states = NULL;

	return;
}

struct render_lighting *object_get_cached_render_lighting(
	long object_index,
	real level_of_detail_pixels)
{
	static struct render_lighting lighting_storage;
	long render_state_index = object_get_cached_render_state(
		object_index,
		level_of_detail_pixels);

	if (render_state_index != NONE)
	{
		return &object_render_state_get(render_state_index)->lighting;
	}

	lights_prepare_for_object_static(object_index, &lighting_storage);
	/* port: Royale's Pelicans' bay lit (port/linux/game/royale_cinema.c) */
	royale_cinema_object_lighting(object_index, &lighting_storage);
	lights_prepare_for_object_dynamic(object_index, &lighting_storage);

	return &lighting_storage;
}

/* port: the object's lighting as it was last drawn, if it was, the cache
left as it is (a projectile deleted, drawn a tick longer:
port/linux/game/render_interpolation.c) */
boolean render_objects_port_last_lighting(
	long object_index,
	struct render_lighting *lighting)
{
	struct object_datum *object = object_get(object_index);

	if (object->object.cached_render_state_index == NONE ||
		!datum_try_and_get(cached_object_render_states, object->object.cached_render_state_index) ||
		object_render_state_get(object->object.cached_render_state_index)->object_index != object_index)
	{
		if (render_objects_pt_neutral_lighting_valid &&
			render_objects_pt_fast_projectiles[
				DATUM_INDEX_TO_ABSOLUTE_INDEX(object_index) & PT_FAST_PROJECTILES_MASK] ==
				object_index)
		{
			*lighting = render_objects_pt_neutral_lighting;
			return TRUE;
		}
		return FALSE;
	}
	*lighting = object_render_state_get(object->object.cached_render_state_index)->lighting;

	return TRUE;
}

void render_objects(
	void)
{
	struct object_render_data data;
	boolean first_person_pass = FALSE;

	profile_enter(render_objects_section);

	rasterizer_models_begin(FALSE);
	/* port: display.temporal_aa: the window's objects draw their motion
	too (not in display.ambient_occlusion "world"'s pre-pass:
	port/linux/game/motion_vectors.c) */
	if (!render_world_ao_prepass || render_world_ao_again)
		motion_vectors_objects(TRUE);
	/* port: (nor found again where the window's walk, played twice by the
	renderer, is walked a second time: render_world_ao_again) */
	if (!rendered_objects_found_early && !render_world_ao_again)
	{
		find_rendered_objects();
	}
	rendered_objects_found_early = render_world_ao_prepass && !render_world_ao_again;

	data.shadow = FALSE;

	do
	{
		if (first_person_pass != rasterizer_debug_options.draw_first_person_weapon_first)
		{
			/* port: display.ambient_occlusion "world" leaves the first-person
			weapon as it is (port/linux/game/world_ao.c) */
			world_ao_first_person(TRUE);
			first_person_weapon_draw();
			world_ao_first_person(FALSE);
		}
		else
		{
			process_rendered_objects(&data);
		}

		first_person_pass = !first_person_pass;
	}
	while (first_person_pass);
	/* port: display.ambient_occlusion "world": no object drawn now (the
	structure next: port/linux/game/world_ao.c) */
	world_ao_object_begin(NONE);
	/* port: the projectiles deleted in the last tick, drawn through it
	(port/linux/game/render_interpolation.c) */
	render_interpolation_ghosts_draw();
	if (!render_world_ao_prepass || render_world_ao_again)
		motion_vectors_objects(FALSE);

	rasterizer_models_end();

	profile_exit(render_objects_section);

	return;
}

/* port: the object render_object_outline draws alone (NONE: none) */
static long render_outline_root = NONE;
/* port: port/linux/game/menu_spartan.c */
boolean menu_spartan_object(long object_index);
/* port: port/linux/game/glassed_map.c */
boolean glassed_map_hides_object(long object_index);
real_matrix4x3 const *menu_spartan_node_matrices(long object_index, real_matrix4x3 const *nodes);
/* port: port/linux/game/first_person_legs.c */
boolean first_person_legs_wanted(long object_index);
real_matrix4x3 const *first_person_legs_node_matrices(long object_index, real_matrix4x3 const *nodes);
real_matrix4x3 const *first_person_legs_shadow_node_matrices(long object_index, real_matrix4x3 const *nodes);
#ifdef HALO_VR
/* port: port/linux/game/vr_death.c */
real_matrix4x3 const *vr_death_body_nodes(long object_index, real_matrix4x3 const *nodes);
/* port: port/linux/game/vr_grab.c */
boolean vr_grab_highlight(long object_index, struct render_lighting const *given, struct render_lighting *lighting,
	struct render_model_effect *model_effect);
#endif
/* port: port/linux/game/shield_color.c */
real_rgb_color const *shield_color_colors(long unit_index, real_rgb_color const *colors);

/* port: an object and what it carries drawn alone, lit as given, in the view
the rasterizer has now (the menus' Spartan, in its own: port/linux/game/
menu_spartan.c), between rasterizer_models_begin and _end */
void render_object_alone(
	long object_index,
	struct render_lighting *lighting)
{
	struct object_render_data data;
	struct render_model_effect model_effect;

	csmemset(&data, 0, sizeof(data));
	data.object_index = object_index;
	data.lighting = lighting;
	data.shadow = FALSE;
	data.no_planar_fog = TRUE;
	model_effect.type = _render_model_effect_type_none;
	model_effect.modifier_shader = NULL;
	model_effect.modifier_animation.values = NULL;
	model_effect.modifier_animation.colors = NULL;
	render_object_list(&data, &model_effect, object_index);
}

void render_object_shadows(
	void)
{
	profile_enter(render_object_shadows_section);
	rt_shadows_measure(TRUE); /* port: (HALO_SHADOW_TIMES: rt_shadows.c) */

	/* port: with ray-traced lighting lit live (lt2 / PT), every light's
	shadows are traced directly; skip the classic shadow atlas, convolve,
	and receiver pass entirely (port/linux/game/lt_lights.c) */
	if (halo_world_rt_compose_owned() || (lt_lights_pass_on() && lt_lights_real_sky()))
	{
		rt_shadows_measure(FALSE);
		profile_exit(render_object_shadows_section);
		return;
	}

	/* port: display.shadows "ray_traced": the casters' shadows found by the
	GPU's ray queries, none of the below (no atlas, blur, receivers' walk
	or draws: port/linux/game/rt_shadows.c) */
	if (render_shadows && rt_shadows_on())
	{
		render_object_rt_shadows(FALSE);
		rt_shadows_measure(FALSE);
		profile_exit(render_object_shadows_section);
		return;
	}

	/* port: display.contact_shadows: the casters' contact shadows found from
	the depth, beside the classic shadows, the darker of the two kept: the
	light taken here, before the receivers, the pass drawn after them
	(port/linux/game/contact_shadows.c) */
	if (render_shadows && contact_shadows_on())
		render_object_rt_shadows(TRUE);

	if (render_shadows)
	{
		struct object_render_data data;

		rasterizer_environment_shadows_begin();

		/* port: the casters into the shadow atlas, all of them blurred at
		once, then each one's receivers (rasterizer_xbox_shadows.c) */
		deferred_shadow_count = 0;
		/* port: the retained casters: those kept from the frame
		before are this view's (rasterizer_xbox_shadows.c) */
		rasterizer_shadow_retained_view(
			(render.window_index & 0xff) |
			((render.local_player_index & 0xff) << 8) |
			((render.camera.mirrored != FALSE) << 16));
		rasterizer_shadow_atlas_begin();

		data.shadow = TRUE;
		process_rendered_objects(&data);

		/* port: (as above) */
		rasterizer_shadow_atlas_convolve();
		{
			short index;

			for (index = 0; index < deferred_shadow_count; index++)
			{
				rasterizer_shadow_atlas_receive(deferred_shadows[index].region);
				data.shadow_matrix = deferred_shadows[index].shadow_matrix;
				data.shadow_bounding_radius = deferred_shadows[index].shadow_bounding_radius;
				render_object_shadow_end(&data);
			}
		}
		rasterizer_shadow_atlas_end();

		rasterizer_environment_shadows_end();
		/* port: (display.contact_shadows, above: after the receivers) */
		contact_shadows_draw();
	}

	rt_shadows_measure(FALSE);
	profile_exit(render_object_shadows_section);

	return;
}

/* ---------- private code */

static boolean object_is_first_person_camera(
	long object_index)
{
	long unit_index = (local_player_get_player_index(render.local_player_index) == NONE)
		? NONE
		: player_get(local_player_get_player_index(render.local_player_index))->unit_index;

#ifdef HALO_VR
	{
		/* the VR mode's view from the player's head in a vehicle's seat
		(port/linux/game/vr_render.c) */
		extern boolean vr_render_hides_object(long object_index);

		if (vr_render_hides_object(object_index))
			return TRUE;
	}
#endif
	{
		/* port: a dead player's view through a teammate's eyes, that
		teammate's body hidden (port/linux/game/dead_spectate.c) */
		extern long dead_spectate_eyes_unit(short local_player_index);

		if (object_index != NONE && object_index == dead_spectate_eyes_unit(render.local_player_index))
			return TRUE;
	}
	{
		/* port: a teammate's feed in the HUD's Spartan link, drawn from
		their eyes, their body hidden (port/linux/game/spartan_link.c) */
		extern long spartan_link_hidden_unit(void);

		if (object_index != NONE && object_index == spartan_link_hidden_unit())
			return TRUE;
	}
	return (unit_index == object_index &&
		director_get_perspective(render.local_player_index) ==
			_director_perspective_first_person) ||
		scripted_camera_object_is_first_person_camera(object_index);
}

static void find_rendered_objects(
	void)
{
	object_marker_begin();

	render_object_globals.rendered_object_count = structure_visibility_find_objects(
		render_object_globals.rendered_object_indices,
		MAXIMUM_RENDERED_OBJECTS,
		cluster_get_first_collideable_object,
		cluster_get_next_collideable_object,
		object_get_render_bounding_sphere,
		object_unmarked_function,
		object_mark_function);

	render_object_globals.rendered_object_count += structure_visibility_find_objects(
		&render_object_globals.rendered_object_indices[
			render_object_globals.rendered_object_count],
		MAXIMUM_RENDERED_OBJECTS - render_object_globals.rendered_object_count,
		cluster_get_first_noncollideable_object,
		cluster_get_next_noncollideable_object,
		object_get_render_bounding_sphere,
		object_unmarked_function,
		object_mark_function);

#ifdef HALO_PORT_RAGDOLLS
	/* port: the dead bodies' ragdolls, found in the clusters they lie in,
	wherever the game has their bodies (port/linux/game/ragdolls.c) */
	render_object_globals.rendered_object_count += ragdolls_find_rendered(
		&render_object_globals.rendered_object_indices[render_object_globals.rendered_object_count],
		MAXIMUM_RENDERED_OBJECTS - render_object_globals.rendered_object_count,
		object_unmarked_function,
		object_mark_function);
#endif

	object_marker_end();

	/* port: not the menus' Spartans, which are drawn in a view of their own
	among the menus' widgets (port/linux/game/menu_spartan.c) */
	{
		short index, kept = 0;

		for (index = 0; index < render_object_globals.rendered_object_count; index++)
		{
			long object_index = render_object_globals.rendered_object_indices[index];

			/* port: (nor what moves in Glassed's map's picture:
			port/linux/game/glassed_map.c) */
			if (!menu_spartan_object(object_index) && !glassed_map_hides_object(object_index))
				render_object_globals.rendered_object_indices[kept++] = object_index;
		}
		render_object_globals.rendered_object_count = kept;
	}

	if (render_object_globals.rendered_object_count == MAXIMUM_RENDERED_OBJECTS &&
		!reported_rendered_object_overflow)
	{
		error(_error_silent, "MAXIMUM_RENDERED_OBJECTS exceeded.");
		reported_rendered_object_overflow = TRUE;
	}

	return;
}

static real object_get_level_of_detail_pixels(
	long object_index)
{
	real_point3d center;
	real radius;

	if (cinematic_in_progress() &&
		TEST_FLAG(object_get(object_index)->object.flags, _object_movie_star_bit))
	{
		return REAL_MAX;
	}

	object_get_bounding_sphere(object_index, &center, &radius);

#ifdef HALO_VR
	{
		/* the VR mode's eye pass: in the eyes' pixels, not the centre
		view's (port/linux/game/vr_render.c) */
		extern real vr_render_level_of_detail_scale(void);

		return render_frustum_sphere_diameter_in_pixels(&render.frustum, &center, radius) *
			vr_render_level_of_detail_scale();
	}
#else
	{
		/* port: display.panini draws the view's middle larger than the
		frustum has it (port/linux/game/panini.c): the size it is drawn at
		there */
		real pixels = render_frustum_sphere_diameter_in_pixels(&render.frustum, &center, radius);
		real panini_scale = panini_center_scale();

		return panini_scale != 1.0f ? pixels * panini_scale : pixels;
	}
#endif
}

/* port: an object's size on the screen as its level of detail is chosen
(the ray-traced scene's models at the level drawn: port/linux/game/
world_rt_game.c) */
real render_objects_port_level_of_detail_pixels(
	long object_index)
{
	return object_get_level_of_detail_pixels(object_index);
}

/* port: whether object_index is drawn in this window as the local first-person
camera's legs (custom pose with upper body collapsed, differing from the full
3P RT skinned mesh: rasterizer_xbox_active_camouflage.c) */
boolean render_objects_port_first_person_legs(
	long object_index)
{
	return object_index != NONE &&
		!render.camera.mirrored &&
		object_is_first_person_camera(object_index) &&
		first_person_legs_wanted(object_index);
}

static void render_object_list(
	struct object_render_data *data,
	struct render_model_effect const *parent_model_effect,
	long object_index)
{
	while (object_index != NONE)
	{
		struct object_datum *object = object_get(object_index);
		/* port: the player's own legs, seen looking down in first person
		(port/linux/game/first_person_legs.c): its body drawn from its belly
		down, nothing it carries; its shadow the whole body's, placed as the
		legs are */
		boolean first_person_camera = object_is_first_person_camera(object_index);
		boolean legs = !render.camera.mirrored &&
			first_person_camera && first_person_legs_wanted(object_index);
		real_matrix4x3 const *base_node_matrices = object_get_node_matrices(object_index);
		real_matrix4x3 const *node_matrices = !legs ? base_node_matrices :
			data->shadow ? first_person_legs_shadow_node_matrices(object_index, base_node_matrices) :
			first_person_legs_node_matrices(object_index, base_node_matrices);

#ifdef HALO_VR
		/* port: the VR mode's dead player's body, seen from where its head
		was, its head shrunk into its neck while it is at the eye
		(port/linux/game/vr_death.c) */
		if (!legs && !data->shadow && !render.camera.mirrored)
			node_matrices = vr_death_body_nodes(object_index, node_matrices);
#endif
		/* port: the menus' Spartan and its rifle, posed on the menus' frame
		clock while its view draws it (port/linux/game/menu_spartan.c) */
		if (!legs && !data->shadow)
			node_matrices = menu_spartan_node_matrices(object_index, node_matrices);
		if (!first_person_camera || render.camera.mirrored || (legs && node_matrices))
		{
			struct render_model_effect model_effect;

			if (!data->shadow)
			{
				match_assert(
					"c:\\halo\\SOURCE\\render\\render_objects.c",
					390,
					parent_model_effect);

				model_effect = *parent_model_effect;

				/* a modifier effect is not inherited by an object's children */
				if (parent_model_effect->type == _render_model_effect_type_modifier)
				{
					model_effect.type = _render_model_effect_type_none;
					model_effect.modifier_shader = NULL;
					model_effect.modifier_animation.values = NULL;
					model_effect.modifier_animation.colors = NULL;
				}
				else
				{
					/* January copies the parent effect again on this path (a second block copy in
					   both the PC and Xbox builds) */
					model_effect = *parent_model_effect;
				}
			}

			if (!TEST_FLAG(object->object.flags, _object_invisible_bit))
			{
				struct object_definition *definition =
					object_definition_get(object->definition_index);
				real level_of_detail_pixels = object_get_level_of_detail_pixels(object_index);
				struct render_lighting *lighting = data->lighting;
				/* port: its function values and change colors (and below, a
				unit's camouflage) between the last two ticks', as its pose
				is (port/linux/game/render_interpolation.c) */
				real_rgb_color const *change_colors = render_interpolation_object_change_colors(object_index);
				real const *function_values = render_interpolation_object_function_values(object_index);
#ifdef HALO_VR
				struct render_lighting grab_lighting;
#endif

				match_assert(
					"c:\\halo\\SOURCE\\render\\render_objects.c",
					415,
					data->lighting);

				if (!data->shadow)
				{
					if (definition->object.modifier_shader.index != NONE)
					{
						model_effect.modifier_shader = shader_definition_get(
							definition->object.modifier_shader.index);
						if (shader_type_is_valid_for_modifier(
							model_effect.modifier_shader->base.type))
						{
							/* port: a local player's shield in the color
							chosen for it (port/linux/game/shield_color.c) */
							model_effect.modifier_animation.colors =
								TEST_FLAG(_object_mask_unit, object->object.type) ?
									shield_color_colors(object_index, change_colors) :
									change_colors;
							/* port: an overshield as it rises and lasts
							(port/linux/game/overshield_effect.c) */
							model_effect.modifier_animation.values =
								TEST_FLAG(_object_mask_unit, object->object.type) ?
									overshield_effect_values(object_index, function_values, FALSE) :
									function_values;
						}
						else
						{
							error(
								_error_silent,
								"### ERROR invalid modifier shader",
								model_effect.modifier_shader->base.type);
							model_effect.modifier_shader = NULL;
						}
					}

					if (TEST_FLAG(_object_mask_unit, object->object.type))
					{
						real super_amount;
						real active_camouflage = render_interpolation_unit_camouflage(object_index, &super_amount);

						if (active_camouflage > 0.f)
						{
							model_effect.type =
								_render_model_effect_type_active_camouflage;
							model_effect.source_object_index = object_index;
							model_effect.source_object_centroid =
								object->object.bounding_sphere_center;
							model_effect.intensity = active_camouflage;
							model_effect.parameter = super_amount;
						}
					}

					if (TEST_FLAG(
						definition->object.flags,
						_object_transparency_self_occludes_bit))
					{
						model_effect.type = _render_model_effect_type_modifier;
						model_effect.source_object_index = object_index;
						model_effect.source_object_centroid =
							object->object.bounding_sphere_center;
					}

					{
						struct object_header_datum *object_header =
							object_header_get(object_index);
						char name[512];
						real_point3d text_point;

						if (debug_inactive_objects &&
							object->object.parent_object_index == NONE &&
							!TEST_FLAG(object_header->flags, _object_header_active_bit) &&
							definition->object.model.index != NONE)
						{
							/* point_from_line3d(center, global_up3d, 0.2f, &text_point), expanded so this
							   object does not emit the real_math.h point_from_line3d COMDAT */
							real_point3d const *center = &object->object.bounding_sphere_center;

							text_point.x = global_up3d->i * 0.2f + center->x;
							text_point.y = global_up3d->j * 0.2f + center->y;
							text_point.z = global_up3d->k * 0.2f + center->z;

							sprintf(
								name,
								"inactive %s",
								tag_name_strip_path(tag_get_name(object->definition_index)));

							render_debug_point(
								FALSE,
								center,
								object->object.bounding_sphere_radius,
								global_real_argb_blue);
							render_debug_string_at_point(
								FALSE,
								&text_point,
								name,
								global_real_argb_blue);
						}
					}

					/* port: Wave 16A — Mode 2 VisBuf PT rasterizes opaque world models
					directly from rt.meshes[]. Evict redundant D3D8 submission for
					VisBuf-owned world models: skip render_model() entirely when the
					model is pure opaque with no active modifier shader, or tell
					rasterizer_xbox_models.c to skip only its opaque parts when it has
					transparent/decal parts or an active modifier shield. Always keep
					active-camo, projectiles, Cortana, custom-posed models (FP legs,
					menu Spartan), mirrors, and child/widget traversal intact. */
					{
						boolean pt_visbuf_owned = render_objects_pt_visbuf_skip_opaque &&
							!legs &&
							node_matrices == base_node_matrices &&
							object->object.type != _object_type_projectile &&
							object->object.type != _object_type_sound_scenery &&
							model_effect.type == _render_model_effect_type_none &&
							!TEST_FLAG(definition->object.flags, _object_transparency_self_occludes_bit) &&
							(object->object.parent_object_index != NONE ||
							 TEST_FLAG(object->object.flags, _object_connected_to_map_bit));
						boolean pt_skip_whole_model = pt_visbuf_owned &&
							definition->object.model.index != NONE &&
							!model_needs_classic_lighting(definition->object.model.index) &&
							!rasterizer_model_modifier_shader_active(
								model_effect.modifier_shader,
								model_effect.modifier_animation.values);

						if (!pt_skip_whole_model)
						{
							/* port: display.ambient_occlusion "world": the object drawn
							(its own proxies do not shade it; its reference:
							port/linux/game/world_ao.c) */
							/* port: custom-posed draws (first-person legs, VR death body, menu
							Spartan) differ from hit_skinned's full 3rd-person pose: keep
							rays_owner intact but clear object_key before halo_world_ao_object
							reads it so Mode 0 falls back to Xbox VS skinning */
							world_ao_object_begin_posed(object_index,
								legs || node_matrices != base_node_matrices);
							/* port: display.temporal_aa: its nodes, kept for its motion
							(port/linux/game/motion_vectors.c) */
							motion_vectors_object(object_index, 0, node_matrices);
#ifdef HALO_VR
							/* port: a weapon the VR mode's right hand reaches for, lit
							up as the holsters' weapons are (port/linux/game/
							vr_grab.c) */
							if (vr_grab_highlight(object_index, data->lighting, &grab_lighting, &model_effect))
								lighting = &grab_lighting;
							/* port: not the vehicle about the eye in a feed cockpit
							(its cockpit is drawn below: port/linux/game/vr_cabin.c) */
							if (!vr_cabin_hides_model(object_index))
#endif
							{
								if (pt_visbuf_owned)
									rasterizer_models_pt_skip_opaque_set(TRUE);
								render_model(
									definition->object.model.index,
									level_of_detail_pixels,
									node_matrices,
									object->object.region_permutations,
									change_colors,
									function_values,
									lighting,
									&object->object.bounding_sphere_center,
									object->object.bounding_sphere_radius,
									&model_effect,
									object_index,
									object->object.forced_shader_permutation_index,
									data->no_planar_fog ? FLAG(_render_model_no_planar_fog_bit) : 0);
								if (pt_visbuf_owned)
									rasterizer_models_pt_skip_opaque_set(FALSE);
							}
#ifdef HALO_VR
							/* port: the VR mode's cabin about the first player's seat,
							what the vehicle's model lacks for the view from it, drawn as
							the model was (port/linux/game/vr_cabin.c) */
							vr_cabin_draw(
								object_index,
								definition->object.model.index,
								node_matrices,
								change_colors,
								function_values,
								data->lighting,
								&model_effect);
#endif
						}
					}

					if (debug_objects)
					{
						object_type_render_debug(object_index);
					}
				}
				else
				{
					render_model(
						definition->object.model.index,
						level_of_detail_pixels * 0.3f,
						node_matrices,
						object->object.region_permutations,
						change_colors,
						function_values,
						data->lighting,
						&object->object.bounding_sphere_center,
						object->object.bounding_sphere_radius,
						NULL,
						object_index,
						object->object.forced_shader_permutation_index,
						FLAG(_render_model_shadow_bit));
				}
			}

			/* port: (not in display.ambient_occlusion "world"'s pre-pass: the
			widgets draw as transparent geometry, queued for later) */
			if (!data->shadow && !legs && object->object.first_widget_index != NONE &&
				!render_world_ao_prepass)
			{
				struct render_animation animation;

				/* port: (between the ticks', as above) */
				animation.colors = render_interpolation_object_change_colors(object_index);
				animation.values = render_interpolation_object_function_values(object_index);
				widgets_render(object_index, data->lighting, &animation);
			}

			if (object->object.first_child_object_index != NONE && !legs)
			{
				render_object_list(
					data,
					data->shadow ? NULL : &model_effect,
					object->object.first_child_object_index);
			}
		}

		/* port: (render_object_outline: the object alone, not those after it) */
		if (object_index == render_outline_root)
			break;
		object_index = object->object.next_object_index;
	}

	return;
}

/* port: a pinged object and what it carries drawn as its shadow's casters
are, in the view the rasterizer has now: its outline's passes (port/linux/
game/network_markers.c, rasterizer_xbox_shadows.c's rasterizer_ping_outline_*) */
void render_object_outline(
	long object_index)
{
	static struct render_lighting lighting;
	struct object_render_data data;

	csmemset(&data, 0, sizeof(data));
	data.object_index = object_index;
	data.lighting = &lighting;
	data.shadow = TRUE;
	data.no_planar_fog = TRUE;
	render_outline_root = object_index;
	render_object_list(&data, NULL, object_index);
	render_outline_root = NONE;
}

static void interpolate_real_rgb_color(
	union real_rgb_color *color,
	union real_rgb_color const *desired_color,
	real maximum_delta)
{
	color->red += PIN(
		desired_color->red - color->red,
		-maximum_delta,
		maximum_delta);

	color->green += PIN(
		desired_color->green - color->green,
		-maximum_delta,
		maximum_delta);

	color->blue += PIN(
		desired_color->blue - color->blue,
		-maximum_delta,
		maximum_delta);

	return;
}

static void interpolate_real_argb_color(
	union real_argb_color *color,
	union real_argb_color const *desired_color,
	real maximum_delta)
{
	color->alpha += PIN(
		desired_color->alpha - color->alpha,
		-maximum_delta,
		maximum_delta);

	color->red += PIN(
		desired_color->red - color->red,
		-maximum_delta,
		maximum_delta);

	color->green += PIN(
		desired_color->green - color->green,
		-maximum_delta,
		maximum_delta);

	color->blue += PIN(
		desired_color->blue - color->blue,
		-maximum_delta,
		maximum_delta);

	return;
}

static void interpolate_normal(
	real_vector3d *normal,
	real_vector3d const *desired_normal,
	real maximum_delta)
{
	normal->i += PIN(
		desired_normal->i - normal->i,
		-maximum_delta,
		maximum_delta);

	normal->j += PIN(
		desired_normal->j - normal->j,
		-maximum_delta,
		maximum_delta);

	normal->k += PIN(
		desired_normal->k - normal->k,
		-maximum_delta,
		maximum_delta);

	normalize3d(normal);

	return;
}

static boolean render_object_shadow_begin(
	struct object_render_data *data,
	real level_of_detail)
{
	real_point3d center;
	real radius;
	real_vector3d shadow_right;
	union real_rgb_color shadow_color;
	struct object_datum *object;
	real shadow_intensity = level_of_detail;

	/* port: the light-transport pass's sun shadow drawn for it in place of
	this one (port/linux/game/lt_lights.c) */
	if (lt_lights_sun_shadow(data->object_index))
		return FALSE;

	object_get_bounding_sphere(data->object_index, &center, &radius);

	perpendicular3d(&data->lighting->shadow_vector, &shadow_right);
	normalize3d(&shadow_right);
	matrix4x3_from_point_and_vectors(
		&data->shadow_matrix,
		&center,
		&shadow_right,
		&data->lighting->shadow_vector);

	shadow_color = data->lighting->shadow_color;

	object = object_get(data->object_index);
	if (TEST_FLAG(_object_mask_unit, object->object.type))
	{
		/* port: (between the last two ticks', as the unit is drawn) */
		real super_amount;
		real active_camouflage = render_interpolation_unit_camouflage(data->object_index, &super_amount);

		if (active_camouflage > 0.f)
		{
			shadow_intensity = (1.f - active_camouflage) * level_of_detail;
		}
	}

	shadow_color.red = shadow_color.red * shadow_intensity + (1.f - shadow_intensity);
	shadow_color.green = shadow_color.green * shadow_intensity + (1.f - shadow_intensity);
	shadow_color.blue = shadow_color.blue * shadow_intensity + (1.f - shadow_intensity);

	/* port: the shadow volume's radius as the rasterizer gives it, the
	object's own, also where it sets nothing up (a mirror's window, not the
	primary target): its receivers are walked all the same
	(render_object_shadow_end), and the value left from the frame before, or
	the stack's, could be no radius at all (c40's mirror: structures.c's
	radius>=0 assert) */
	data->shadow_bounding_radius = radius;
	return rasterizer_environment_shadow_begin(
		data->object_index,
		&data->shadow_matrix,
		&shadow_color,
		radius,
		&data->shadow_bounding_radius);
}

static void shadow_volume_plane_pair(
	real_vector3d const *normal,
	real_point3d const *point,
	real_plane3d *plane,
	real_plane3d *opposite_plane)
{
	plane->n = *normal;
	plane->d = dot_product3d(normal, (real_vector3d const *)point);
	negate_vector3d(&plane->n, &opposite_plane->n);
	opposite_plane->d = -plane->d;

	return;
}

static void render_object_shadow_end(
	struct object_render_data *data)
{
	real_plane3d shadow_volume_planes[NUMBER_OF_SHADOW_VOLUME_PLANES];
	real_rectangle3d shadow_volume_bounds;

	shadow_volume_plane_pair(
		&data->shadow_matrix.up,
		&data->shadow_matrix.position,
		&shadow_volume_planes[0],
		&shadow_volume_planes[1]);
	shadow_volume_planes[0].d -= data->shadow_bounding_radius * 0.5f;
	shadow_volume_planes[1].d -= data->shadow_bounding_radius * 4.f;

	shadow_volume_plane_pair(
		&data->shadow_matrix.forward,
		&data->shadow_matrix.position,
		&shadow_volume_planes[2],
		&shadow_volume_planes[3]);
	shadow_volume_planes[2].d -= data->shadow_bounding_radius;
	shadow_volume_planes[3].d -= data->shadow_bounding_radius;

	shadow_volume_plane_pair(
		&data->shadow_matrix.left,
		&data->shadow_matrix.position,
		&shadow_volume_planes[4],
		&shadow_volume_planes[5]);
	shadow_volume_planes[4].d -= data->shadow_bounding_radius;
	shadow_volume_planes[5].d -= data->shadow_bounding_radius;

	shadow_volume_bounds.x1 =
		ABS(data->shadow_matrix.forward.i) + ABS(data->shadow_matrix.left.i);
	shadow_volume_bounds.x0 = -shadow_volume_bounds.x1;
	shadow_volume_bounds.y1 =
		ABS(data->shadow_matrix.forward.j) + ABS(data->shadow_matrix.left.j);
	shadow_volume_bounds.y0 = -shadow_volume_bounds.y1;
	shadow_volume_bounds.z1 =
		ABS(data->shadow_matrix.forward.k) + ABS(data->shadow_matrix.left.k);
	shadow_volume_bounds.z0 = -shadow_volume_bounds.z1;

	shadow_volume_bounds.x0 += (data->shadow_matrix.up.i <= 0.f)
		? data->shadow_matrix.up.i * 4.f
		: data->shadow_matrix.up.i * -0.5f;
	shadow_volume_bounds.x1 += (data->shadow_matrix.up.i > 0.f)
		? data->shadow_matrix.up.i * 4.f
		: data->shadow_matrix.up.i * -0.5f;
	shadow_volume_bounds.y0 += (data->shadow_matrix.up.j <= 0.f)
		? data->shadow_matrix.up.j * 4.f
		: data->shadow_matrix.up.j * -0.5f;
	shadow_volume_bounds.y1 += (data->shadow_matrix.up.j > 0.f)
		? data->shadow_matrix.up.j * 4.f
		: data->shadow_matrix.up.j * -0.5f;
	shadow_volume_bounds.z0 += data->shadow_matrix.up.k * 4.f;
	shadow_volume_bounds.z1 -= data->shadow_matrix.up.k * 0.5f;

	shadow_volume_bounds.x0 = shadow_volume_bounds.x0 * data->shadow_bounding_radius +
		data->shadow_matrix.position.x;
	shadow_volume_bounds.x1 = shadow_volume_bounds.x1 * data->shadow_bounding_radius +
		data->shadow_matrix.position.x;
	shadow_volume_bounds.y0 = shadow_volume_bounds.y0 * data->shadow_bounding_radius +
		data->shadow_matrix.position.y;
	shadow_volume_bounds.y1 = shadow_volume_bounds.y1 * data->shadow_bounding_radius +
		data->shadow_matrix.position.y;
	shadow_volume_bounds.z0 = shadow_volume_bounds.z0 * data->shadow_bounding_radius +
		data->shadow_matrix.position.z;
	shadow_volume_bounds.z1 = shadow_volume_bounds.z1 * data->shadow_bounding_radius +
		data->shadow_matrix.position.z;

	structure_render_shadow(
		&data->shadow_matrix.position,
		data->shadow_bounding_radius * 4.f,
		&shadow_volume_bounds,
		NUMBER_OF_SHADOW_VOLUME_PLANES,
		shadow_volume_planes);

	rasterizer_environment_shadow_end();

	return;
}

/* port: (above) */
static void render_object_shadow_defer(
	struct object_render_data *data,
	short region)
{
	match_assert(
		"c:\\halo\\SOURCE\\render\\render_objects.c",
		0,
		deferred_shadow_count < RASTERIZER_SHADOW_ATLAS_REGIONS);

	deferred_shadows[deferred_shadow_count].shadow_matrix = data->shadow_matrix;
	deferred_shadows[deferred_shadow_count].shadow_bounding_radius = data->shadow_bounding_radius;
	deferred_shadows[deferred_shadow_count].region = region;
	deferred_shadow_count++;

	return;
}

static void object_render_state_refresh(
	long render_state_index,
	long object_index,
	real level_of_detail_pixels,
	boolean rebuild)
{
	struct object_render_state *state = object_render_state_get(render_state_index);
	long scene_age = render.scene_index - state->render_scene_index;
	long render_age = render.frame_index - state->render_frame_index;
	/* The native builds draw several frames per tick
	(port/linux/game/render_interpolation.c), and a refresh moves the lighting
	a fixed step toward its target: refresh at the intervals in ticks the
	Xbox refreshed at in frames, so lighting changes as fast as it did. */
	long refresh_age = game_time_get() - state->refresh_frame_index;
	boolean refresh = FALSE;

	if (refresh_age < 0 || scene_age < 0)
	{
		scene_age = 1;
		refresh_age = 1;
	}
	if (render_age < 0)
	{
		render_age = 1;
	}

	if (TEST_FLAG(object_get(object_index)->object.flags, _object_static_lighting_recompute_bit))
	{
		/* port: scale 480p lighting refresh cutoffs to display resolution (display.model_detail) */
		real scaled_pixels = level_of_detail_pixels * halo_model_detail_scale(FALSE);

		if (scaled_pixels > OBJECT_RENDER_STATE_LARGE_PIXELS)
		{
			refresh = refresh_age > 0;
		}
		else if (scaled_pixels > OBJECT_RENDER_STATE_SMALL_PIXELS)
		{
			refresh = refresh_age > OBJECT_RENDER_STATE_LARGE_INTERVAL;
		}
		else
		{
			refresh = refresh_age > OBJECT_RENDER_STATE_SMALL_INTERVAL;
		}
	}

	if (refresh &&
		render_age > 1 &&
		TEST_FLAG(
			object_get(object_index)->object.flags,
			_object_static_lighting_recompute_bit))
	{
		rebuild = TRUE;
	}

	if (rebuild || refresh)
	{
		state->object_index = object_index;
		lights_prepare_for_object_static(object_index, &state->desired_lighting);
		/* port: Royale's Pelicans' bay lit (port/linux/game/royale_cinema.c) */
		royale_cinema_object_lighting(object_index, &state->desired_lighting);
		state->level_of_detail_pixels = level_of_detail_pixels;
		state->refresh_frame_index = game_time_get();
	}

	if (rebuild || scene_age > 0)
	{
		lights_prepare_for_object_dynamic(object_index, &state->desired_lighting);
	}

	if (rebuild || (refresh && !object_light_interpolate))
	{
		state->lighting = state->desired_lighting;
	}
	else
	{
		/* port: keep static lighting queries gated on tick-rate refresh above,
		but advance the smooth blend toward desired_lighting every render frame
		scaled by frame elapsed time so transitions are silky at 120-240 Hz
		while matching Xbox's 30 Hz rate per second. */
		if (object_light_interpolate && (render_age > 0 || refresh))
		{
			real color_delta = 0.0f;
			real shadow_delta = 0.0f;

			if (!game_time_get_paused())
			{
				real frame_ticks = main_get_seconds_elapsed() * (real)TICKS_PER_SECOND;

				if (frame_ticks > 0.0f)
				{
					color_delta = MIN(1.0f, OBJECT_LIGHTING_MAXIMUM_COLOR_DELTA * frame_ticks);
					shadow_delta = MIN(1.0f, OBJECT_LIGHTING_MAXIMUM_SHADOW_VECTOR_DELTA * frame_ticks);
				}
				else if (refresh)
				{
					color_delta = OBJECT_LIGHTING_MAXIMUM_COLOR_DELTA;
					shadow_delta = OBJECT_LIGHTING_MAXIMUM_SHADOW_VECTOR_DELTA;
				}
			}

			if (color_delta > 0.0f)
			{
				real_vector3d velocity;
				struct render_lighting *lighting = &state->lighting;
				struct render_lighting *desired_lighting = &state->desired_lighting;

				match_assert(
					"c:\\halo\\SOURCE\\render\\render_objects.c",
					635,
					state->desired_lighting.distant_light_count==2);

				object_get_velocities(object_index, &velocity, NULL);
				if (velocity.i != 0.f ||
					velocity.j != 0.f ||
					velocity.k != 0.f ||
					object_try_and_get_and_verify_type(object_index, _object_mask_machine))
				{
					interpolate_real_rgb_color(
						&lighting->ambient_color,
						&desired_lighting->ambient_color,
						color_delta);
					interpolate_real_argb_color(
						&lighting->reflection_tint_color,
						&desired_lighting->reflection_tint_color,
						color_delta);
					interpolate_real_rgb_color(
						&lighting->distant_lights[0].color,
						&desired_lighting->distant_lights[0].color,
						color_delta);
					interpolate_normal(
						&lighting->distant_lights[0].direction,
						&desired_lighting->distant_lights[0].direction,
						color_delta);
					interpolate_real_rgb_color(
						&lighting->distant_lights[1].color,
						&desired_lighting->distant_lights[1].color,
						color_delta);
					interpolate_normal(
						&lighting->distant_lights[1].direction,
						&desired_lighting->distant_lights[1].direction,
						color_delta);
					interpolate_normal(
						&lighting->shadow_vector,
						&desired_lighting->shadow_vector,
						shadow_delta);
					interpolate_real_rgb_color(
						&lighting->shadow_color,
						&desired_lighting->shadow_color,
						color_delta);
				}
			}
		}

		if (refresh || scene_age > 0)
		{
			state->lighting.point_light_count = state->desired_lighting.point_light_count;
			state->lighting.point_light_indices[0] =
				state->desired_lighting.point_light_indices[0];
			state->lighting.point_light_indices[1] =
				state->desired_lighting.point_light_indices[1];
			/* port: (and its own lights: render.h, RENDER_LIGHTING_OWN_LIGHT) */
			state->lighting.own_lights_low = state->desired_lighting.own_lights_low;
			state->lighting.own_lights_high = state->desired_lighting.own_lights_high;
		}
	}

	{
		short point_light_index;

		for (point_light_index = 0;
			point_light_index < state->lighting.point_light_count;
			point_light_index++)
		{
			match_assert(
				"c:\\halo\\SOURCE\\render\\render_objects.c",
				690,
				state->lighting.point_light_indices[point_light_index]>=0 &&
					state->lighting.point_light_indices[point_light_index]<debug_rasterizer_light_count);
		}
	}

	state->render_scene_index = render.scene_index;
	state->render_frame_index = render.frame_index;

	return;
}

static long object_get_cached_render_state(
	long object_index,
	real level_of_detail_pixels)
{
	struct object_datum *object = object_get(object_index);
	long render_state_index = NONE;

	if (object->object.cached_render_state_index != NONE &&
		object_render_state_get(object->object.cached_render_state_index)->object_index ==
			object_index)
	{
		render_state_index = object->object.cached_render_state_index;
	}

	if (render_state_index == NONE)
	{
		render_state_index = datum_new(cached_object_render_states);
		if (render_state_index == NONE)
		{
			real oldest_age = REAL_MIN;
			long index;

			for (index = data_next_index(cached_object_render_states, NONE);
				index != NONE;
				index = data_next_index(cached_object_render_states, index))
			{
				real age = (real)(render.scene_index -
					object_render_state_get(index)->render_scene_index);

				if (age < 0.f)
				{
					age = MAXIMUM_OBJECT_RENDER_STATE_AGE;
				}

				if (age > oldest_age)
				{
					oldest_age = age;
					render_state_index = index;
				}
			}
		}

		if (render_state_index != NONE)
		{
			object_render_state_refresh(
				render_state_index,
				object_index,
				level_of_detail_pixels,
				TRUE);
			object->object.cached_render_state_index = render_state_index;
		}
	}
	else
	{
		object_render_state_refresh(
			render_state_index,
			object_index,
			level_of_detail_pixels,
			FALSE);
	}

	return render_state_index;
}

static void render_object(
	struct object_render_data *data)
{
	if (data->shadow)
	{
		struct object_datum *object = object_get(data->object_index);

		/* port: the player's own body casts its shadow in first person
		with its legs drawn (port/linux/game/first_person_legs.c) */
		if ((!object_is_first_person_camera(data->object_index) ||
				(first_person_legs_wanted(data->object_index) && first_person_legs_shadow_node_matrices(
					data->object_index, object_get_node_matrices(data->object_index)))) &&
			!TEST_FLAG(object->object.flags, _object_shadowless_bit) &&
			(!TEST_FLAG(object->object.flags, _object_invisible_bit) ||
				object->object.first_child_object_index != NONE))
		{
			/* port: its size in pixels once, for its lighting and its shadow */
			real level_of_detail_pixels = object_get_level_of_detail_pixels(data->object_index);
			/* port: scale 480p shadow pixel cutoff & fade to display resolution (display.model_detail) */
			real shadow_pixels = level_of_detail_pixels * halo_model_detail_scale(FALSE);
			int stock_detail = halo_model_detail_stock();
			real shadow_min_pixels = stock_detail ? OBJECT_SHADOW_MINIMUM_PIXELS : 10.0f;
			real shadow_fade_scale = stock_detail ? 0.06666667f : (1.0f / 24.0f);
			real shadow_darkness;

			data->lighting = object_get_cached_render_lighting(
				data->object_index,
				level_of_detail_pixels);

			shadow_darkness = 1.f - real_rgb_color_brightness(&data->lighting->shadow_color);

			if (shadow_pixels > shadow_min_pixels &&
				shadow_darkness > OBJECT_SHADOW_MINIMUM_DARKNESS)
			{
				real size_fraction =
					(shadow_pixels - shadow_min_pixels) * shadow_fade_scale;
				real darkness_fraction =
					(shadow_darkness - OBJECT_SHADOW_MINIMUM_DARKNESS) * 9.0909081f;

				size_fraction = PIN(size_fraction, 0.f, 1.f);
				darkness_fraction = PIN(darkness_fraction, 0.f, 1.f);

				if (render_object_shadow_begin(data, darkness_fraction * size_fraction))
				{
					/* port: a caster of the shadow atlas has its receivers drawn
					after every caster's (render_object_shadows) */
					short region;

					/* port: the retained casters: walked for its draws'
					hash first, drawn only if its region of the frame before
					does not hold them (rasterizer_xbox_shadows.c) */
					if (!rasterizer_shadow_retained_fingerprinting())
					{
						render_object_list(data, NULL, data->object_index);
					}
					else
					{
						render_object_list(data, NULL, data->object_index);
						if (!rasterizer_shadow_retained_caster())
						{
							render_object_list(data, NULL, data->object_index);
						}
					}
					region = rasterizer_shadow_atlas_caster_end();
					if (region != NONE)
					{
						render_object_shadow_defer(data, region);
					}
					else
					{
						render_object_shadow_end(data);
					}
				}
			}
		}
	}
	else
	{
		struct object_datum *object = object_get(data->object_index);
		boolean needs_lighting;

		if (!TEST_FLAG(object->object.flags, _object_invisible_bit) ||
			object->object.first_child_object_index != NONE ||
			widgets_need_lighting(object->object.first_widget_index))
		{
			needs_lighting = TRUE;
		}
		else
		{
			needs_lighting = FALSE;
		}

		if (needs_lighting || object->object.first_widget_index != NONE)
		{
			struct object_definition *definition =
				object_definition_get(object->definition_index);

			if (needs_lighting)
			{
				/* port: under pure PT (HALO_PT=1) on a lit-live map, skip classic
				CPU lighting (lights_prepare_for_object_static/dynamic and cache
				interpolation) for hierarchies that do not consume classic CPU
				lighting, supplying the map's neutral lighting struct instead. */
				if (render_objects_pt_opaque_lit &&
					!object_tree_needs_classic_lighting(data->object_index))
				{
					data->lighting = &render_objects_pt_neutral_lighting;
					if (object->object.type == _object_type_projectile &&
						definition->object.model.index != NONE)
					{
						render_objects_pt_fast_projectiles[
							DATUM_INDEX_TO_ABSOLUTE_INDEX(data->object_index) &
								PT_FAST_PROJECTILES_MASK] = data->object_index;
					}
				}
				else
				{
					data->lighting = object_get_cached_render_lighting(
						data->object_index,
						object_get_level_of_detail_pixels(data->object_index));
				}
			}
			else
			{
				data->lighting = NULL;
			}

			if (editor_preprocess_rendered_object(data->object_index, data->lighting))
			{
				struct render_model_effect model_effect;

				model_effect.type = _render_model_effect_type_none;
				model_effect.modifier_shader = NULL;
				model_effect.modifier_animation.values = NULL;
				model_effect.modifier_animation.colors = NULL;

				data->no_planar_fog =
					render.fog.planar_mode != _render_planar_fog_mode_normal ||
					plane3d_distance_to_point(
						&render.fog.plane,
						&object->object.bounding_sphere_center) >
						definition->object.bounding_radius;

				render_object_list(data, &model_effect, data->object_index);
			}
		}
	}

	return;
}

static void process_rendered_objects(
	struct object_render_data *data)
{
	short rendered_object_index;

	/* port: decide once per window whether opaque-only objects can skip
	classic 2001 Xbox CPU lighting under pure PT (excluding no-lattice
	skybox maps such as ui.map where compose.frag uses model_still_light,
	VR builds where vr_grab_highlight/vr_cabin read data->lighting, and
	debug_object_lights visualization) */
	render_objects_pt_opaque_lit = FALSE;
	render_objects_pt_visbuf_skip_opaque = FALSE;
#ifndef HALO_VR
	if (!data->shadow &&
		!debug_object_lights &&
		!main_menu_is_loaded() &&
		halo_world_rt_pt_opaque_lit())
	{
		struct structure_bsp const *bsp = global_structure_bsp_get();

		if (bsp && bsp->lightmaps.count > 0)
		{
			render_objects_pt_opaque_lit = TRUE;
			render_objects_pt_neutral_lighting_prepare(bsp);
			if (!debug_objects &&
				!render_marks_on &&
				!render_enumerating &&
				!rt_export_note_self_illumination &&
				global_window_parameters.rasterizer_target == 0 &&
				!render.camera.mirrored &&
				render.environment_surface_count > 0 &&
				rasterizer_debug_options.drawing_mode == 0 &&
				rasterizer_debug_options.statistics_mode != 2 /* _rasterizer_statistics_mode_enabled */ &&
				world_ao_rt_scene_ready() &&
				halo_world_rt_pt_skip_d3d8_models())
			{
				render_objects_pt_visbuf_skip_opaque = TRUE;
			}
		}
	}
#endif

	for (rendered_object_index = 0;
		rendered_object_index < render_object_globals.rendered_object_count;
		rendered_object_index++)
	{
		data->object_index =
			render_object_globals.rendered_object_indices[rendered_object_index];
		render_object(data);
	}

	render_objects_pt_visbuf_skip_opaque = FALSE;
	render_objects_pt_opaque_lit = FALSE;

	return;
}

/* port: display.shadows "ray_traced": the window's casters, as render_object
and render_object_shadow_begin choose them and their strength, handed to
the backend's pass with their shadow's direction and colour, which traces
them through the ray-traced scene (port/linux/game/rt_shadows.c); the
classic shadows' primary target alone */
static void render_object_rt_shadows(
	boolean contact)
{
	short rendered_object_index;

	if (global_window_parameters.rasterizer_target != 0 /* _rasterizer_target_render_primary */ ||
		!rasterizer_debug_options.draw_environment_shadows)
	{
		return;
	}
	if (contact)
		contact_shadows_begin();
	else
		rt_shadows_begin();
	for (rendered_object_index = 0;
		rendered_object_index < render_object_globals.rendered_object_count;
		rendered_object_index++)
	{
		long object_index = render_object_globals.rendered_object_indices[rendered_object_index];
		struct object_datum *object = object_get(object_index);

		/* port: an object whose sun shadow the light-transport pass casts
		(port/linux/game/lt_lights.c) is no caster here, as in
		render_object_shadow_begin: its shadow is not drawn twice */
		if (!contact && lt_lights_sun_shadow(object_index))
			continue;
		if ((!object_is_first_person_camera(object_index) ||
				(first_person_legs_wanted(object_index) && first_person_legs_shadow_node_matrices(
					object_index, object_get_node_matrices(object_index)))) &&
			!TEST_FLAG(object->object.flags, _object_shadowless_bit) &&
			(!TEST_FLAG(object->object.flags, _object_invisible_bit) ||
				object->object.first_child_object_index != NONE))
		{
			real level_of_detail_pixels = object_get_level_of_detail_pixels(object_index);
			/* port: scale 480p shadow pixel cutoff & fade to display resolution (display.model_detail) */
			real shadow_pixels = level_of_detail_pixels * halo_model_detail_scale(FALSE);
			int stock_detail = halo_model_detail_stock();
			real shadow_min_pixels = stock_detail ? OBJECT_SHADOW_MINIMUM_PIXELS : 10.0f;
			real shadow_fade_scale = stock_detail ? 0.06666667f : (1.0f / 24.0f);
			struct render_lighting *lighting = object_get_cached_render_lighting(object_index, level_of_detail_pixels);
			real shadow_darkness = 1.f - real_rgb_color_brightness(&lighting->shadow_color);

			if (shadow_pixels > shadow_min_pixels &&
				shadow_darkness > OBJECT_SHADOW_MINIMUM_DARKNESS)
			{
				real size_fraction = (shadow_pixels - shadow_min_pixels) * shadow_fade_scale;
				real darkness_fraction = (shadow_darkness - OBJECT_SHADOW_MINIMUM_DARKNESS) * 9.0909081f;
				real strength;
				real_point3d center;
				real radius;

				size_fraction = PIN(size_fraction, 0.f, 1.f);
				darkness_fraction = PIN(darkness_fraction, 0.f, 1.f);
				strength = darkness_fraction * size_fraction;
				if (TEST_FLAG(_object_mask_unit, object->object.type))
				{
					real super_amount;
					real active_camouflage = render_interpolation_unit_camouflage(object_index, &super_amount);

					if (active_camouflage > 0.f)
						strength *= 1.f - active_camouflage;
				}
				object_get_bounding_sphere(object_index, &center, &radius);
				(contact ? contact_shadows_caster : rt_shadows_caster)(
					object_index,
					object->object.first_child_object_index,
					&center.x,
					radius,
					&lighting->shadow_vector.i,
					&lighting->shadow_color.red,
					strength,
					level_of_detail_pixels);
			}
		}
	}
	if (contact)
		contact_shadows_window(&render.camera.position.x);
	else
		rt_shadows_window(&render.camera.position.x);

	return;
}
