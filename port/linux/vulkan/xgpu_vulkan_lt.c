/*
XGPU_VULKAN_LT.C

E1 and E2 of the one light-transport pass (xgpu_vulkan_lt.h;
~/dev/rt2-realtime-design.md, section 7): the view's shadowed flashlight's
direct light, traced at the pre-pass's end (xgpu_vulkan_stream.c, where the
light shadows and the bounce are), from the pre-pass's inputs (each pixel's
distance, normal and owner).

The light is a physical spot: a disk at the lamp on the weapon in hand,
facing the beam, its gel and falloff as rt/tonight's decoding of the tags has
them (the cells' XGPU_DYNAMIC_LIGHTS_FLASHLIGHT texels: the gel projected
from the game's light, as its gel pass projects it, its falloff from there),
taken from the game's gamma to linear light (^2.2), times the cosine at the
receiver and one shadow ray a pixel a frame to a point of the disk (the R2
sequence over the frames from a start of the pixel's own: stratified), into
an RGBA32F image whose rgb is the mean and alpha the count. The mean is
count-based (1/n up to the mode's cap), its history the previous frame's
image at the reprojected point where the previous frame's pre-pass found the
same surface there (distance within 3%, normal within 25 degrees, the same
owner); otherwise it starts again (a disocclusion). The count starts again
everywhere when the light comes or goes or jumps.

The pass is a triangle over the window drawn as the light-shadow passes
are (xgpu_vulkan_light_shadows.c: the backend's draw sets, the occlusion's
with the ray-traced scene, the hit set), its kernels GLSL compiled offline
(lt/e1.vert, lt/e1.frag; tools/vulkan_lt_shaders.py). Its image is then
the one the surfaces read at display.rt_bounce's binding, which the
engine's compose applies once to the material pass's albedos (M3:
lt/compose.frag, xgpu_vulkan_lt_compose).

HALO_LT_E1_DUMP ("1-5,30,100-120": frames counted from the count's last
start) writes the mean at those frames as half floats into HALO_LT_E1_DUMP_DIR
(the current folder by default) as lt_e1_<frame>.rgba16f: a 16-byte header
("LTE1", width, height, frame as uint32) and RGBA rows from the first.
HALO_LT_E1_UNSHADOWED=1 (checking) casts no shadow ray; it and HALO_LT_TABLE_LOG are
read again on each reload, as the other HALO_LT_* settings. Render thread alone.
*/

#include "host.h"
#include "xgpu.h"
#include "xgpu_backend.h"
#include "xgpu_spirv.h"
#include "xgpu_stream.h"
#include "xgpu_vulkan.h"
#include "xgpu_vulkan_denoise.h"
#include "xgpu_vulkan_dlss.h"
#include "xgpu_vulkan_lt.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_exposure.h"
#include "xgpu_vulkan_lt2.h"
#include "xgpu_vulkan_lt_indirect.h"
#include "xgpu_vulkan_lt_lights.h"

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lt/xgpu_vulkan_lt_shaders.inc"
/* (a sky light's sun or fill bound, the light list's) */
#include "../game/lt_sky_fill.h"

/* (debug.pass_times' name of the pass; HALO_VULKAN_DRAW_TIMES' kind) */
#define LT_OWNER "LIGHT TRANSPORT"
#define LT_KIND 0xfa
/* the counts' caps: E2's (the design's diffuse history), the accumulation's */
#define LT_E2_CAP 64
#define LT_ACCUMULATE_CAP (1 << 20)
/* the lamp moved this far in a frame (world units): a jump, the count started again */
#define LT_JUMP 0.25f
/* where the parameters start in the draw set's uniforms (lt/e1.frag's) */
#define LT_PARAMS_OFFSET 1024
#define LT_DUMPS 512

_Static_assert(sizeof(struct xgpu_world_ao_pass) <= LT_PARAMS_OFFSET, "the pass's uniforms before the parameters");
_Static_assert(XGPU_DYNAMIC_LIGHTS_GRID_Z == 16 && XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE_SIZE == 80 &&
	XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_FALLOFF == 32 && XGPU_WORLD_CASCADES == 4 && XGPU_WORLD_AO_INPUT_PRESENT == 0x400u &&
	XGPU_SPIRV_RT_MASK_AO == 0x13u && XGPU_SPIRV_RT_HIT_TEXTURES == 512u &&
	XGPU_SPIRV_RT_GELS == XGPU_VULKAN_RT_GELS && XGPU_SPIRV_BINDING_RT_GELS == 4 && XGPU_VULKAN_RT_GELS == 8u,
	"lt/e1.frag's constants");

/* lt/e1.frag's, std140 */
struct lt_params
{
	float light[4], color[4], forward[4], up[4], left[4], lamp[4];
	int32_t control[4];
	uint32_t owners[4];
	float falloff[XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_FALLOFF];
	/* W2: the dynamic lights' grid (the block's [0], [1]); the table's
	block lights, its suns, LT_LIGHTS_*, COPY_REACH's row */
	float grid[2][4];
	int32_t lights[4];
	/* the level's light sources (lt_emitter_tables): their cells' grid (its
	low corner, 1 / its cell's size), its cells along each axis and the
	groups (0 none), the triangles' and the cells' first texels and the
	triangles */
	float emitter_grid[4];
	int32_t emitter_counts[4];
	int32_t emitter_bases[4];
	/* the unified direct light (the default; HALO_LT_DI=old off, lt/di.glsl; lt_di_*):
	its LT_DI_* flags, the frame's dynamic lights', dynamic groups' and
	grid's first rows; the suns, dynamic lights, level's groups, dynamic
	groups; the grid's middle and first cell; the classes' power, the
	share of candidates drawn by it and the block's rows with a dynamic group
	each (the first) */
	int32_t di[4];
	int32_t di_counts[4];
	float di_grid[4];
	float di_power[4];
	/* (the grid's cells along each axis and all of them; the frame
	before's grid's first row) */
	int32_t di_dims[4];
	int32_t di_before_grid;
};
_Static_assert(LT_PARAMS_OFFSET + sizeof(struct lt_params) <= 192 * 16, "the parameters within the uniforms");
_Static_assert(LT_PARAMS_OFFSET + sizeof(struct lt_params) <= 1536, "the parameters before the indirect light's");
enum
{
	LT_VISIBILITY = 1,
	LT_RESET = 2,
	LT_COPY = 4,
	LT_COPY_GEOMETRIC = 8,
	LT_COPY_SHADED = 16,
	LT_COPY_PRESENT = 32,
	/* (lt/e1.frag's; 64 is the copies' position on rt2/guides) */
	LT_GRADIENT = 128,
	/* (W2's draws: the suns' share off the light; the reservoirs; the
	copy's reach of a row) */
	LT_RESERVOIR = 512,
	LT_COPY_REACH = 1024,
	LT_FINAL = 2048,
	/* (the level's light sources: each cell's share of rays reaching each
	of its groups, lt_emitter_visibility) */
	LT_EMITTER_VISIBILITY = 4096,
	/* (the unified direct light's grid, lt/di.glsl's DI_GRID) */
	LT_DI_GRID = 8192,
	/* (the denoisers' guides, the main draw's extra outputs; with FINAL,
	a guide shown in place of the light: lt/e1.frag's GUIDES, GUIDE_VIEW) */
	LT_GUIDES = 268435456,
	LT_GUIDE_VIEW = 536870912,
};
/* GUIDE_VIEW's control.z: how the guide is shown (lt/e1.frag's
guide_shown), its texel at half the pixel's coordinates (the bounce's) */
enum
{
	LT_SHOW_LIGHT, LT_SHOW_DISTANCE, LT_SHOW_RAW = 15, LT_SHOW_HALF = 16,
	/* (the material check's: its alpha shown as grey, or its colour with an
	alpha of 1, the views' "drawn": lt/e1.frag's GUIDE_VIEW) */
	LT_SHOW_ALPHA_GREY = 32, LT_SHOW_ALPHA_ONE = 64
};
/* the main draw's guides (xgpu_vulkan_lt.h): direct_diffuse, then the
surfaces' own from the engine's material evaluation at each pixel's
primary ray (lt/material.glsl; ~/dev/rt2-material-pass.md, M1a):
diffuse_albedo, specular_albedo, emission */
#define LT_MAIN_GUIDES 4
/* lights[2]'s (lt/e1.frag's LIGHTS_*) */
enum
{
	LT_LIGHTS_FLASHLIGHT = 1,
	LT_LIGHTS_HEROES = 2,
	LT_LIGHTS_RESTIR = 4,
	LT_LIGHTS_REUSE = 8,
	/* (a level lit live: lt/e1.frag's LIGHTS_REAL) */
	LT_LIGHTS_REAL = 16,
	/* (the level's light sources' reservoirs drawn: LIGHTS_EMITTER_REUSE) */
	LT_LIGHTS_EMITTER_REUSE = 32,
};
/* the light table (lt/e1.frag's): a row a light, LT_TABLE_TEXELS RGBA32F
texels; the block's lights' rows by their index there, the suns' from
LT_SUN_ROW */
#define LT_TABLE_TEXELS 8
#define LT_SUN_ROW XGPU_DYNAMIC_LIGHTS_MAXIMUM
#define LT_SUNS 8
/* (past the suns, the view's shadowed flashlight's row: the pass's own E1
light, which no block row carries for the pass; read by the one light
model's forward receivers alone, xgpu_spirv.h's XGPU_SPIRV_LT_FLASHLIGHT_ROW) */
#define LT_FLASHLIGHT_ROW (LT_SUN_ROW + LT_SUNS)
/* (then the level's light sources' strongest groups about the eye, as
panels, for the forward receivers alone: lt_lamp_rows) */
#define LT_LAMP_ROW (LT_FLASHLIGHT_ROW + 1)
#define LT_LAMPS 4
#define LT_TABLE_ROWS (LT_LAMP_ROW + LT_LAMPS)
/* (the pass's own table, the image its kernels read: the block's rows and
the suns' alone, as before the forward receivers; the flashlight's row and
the frame before's rows are in the forward table, an image of their own,
so that nothing the pass reads changes with them) */
#define LT_PASS_ROWS (LT_SUN_ROW + LT_SUNS)
/* the level's light sources (xgpu_vulkan_lt_emitters; ~/dev/rt2-realtime-
design.md section 11) in the pass's table below its rows, from
LT_EMITTER_ROW to LT_TABLE_HEIGHT, its texels in order (a row's 8 in turn):
- a group 2: its first triangle, its triangles, its area, the groups' power
  up to and with it over all of theirs; its radiance and its power's share;
- a triangle 3 (from the triangles' base): its first corner and the group's
  area up to and with it; its two edges from the first corner (the first's w its group);
- a cell of the grid over them LT_EMITTER_CELL_TEXELS (from the cells' base, rows): up to
  LT_EMITTER_CELL_GROUPS groups (-1 none) each with its chance up to and with
  it, the groups that light the cell most by their power over the distance
  squared (lt/e1.frag's emitter_sample mixes in the level's power too) */
#define LT_EMITTER_ROW LT_PASS_ROWS
#define LT_TABLE_HEIGHT 16384
/* the table's texels across: the rows above in its first LT_TABLE_TEXELS,
the unified direct light's list and grid beside them (lt_di_*) */
#define LT_TABLE_WIDTH 24
/* the unified direct light's flags (lt_params' di[0], lt/di.glsl's DI_*) */
enum
{
	LT_DI_ON = 1,
	LT_DI_EMITTERS = 2,
	LT_DI_REUSE = 4,
	LT_DI_GRID_FRESH = 16,
	/* (the re-shade: the frame before's reservoirs bound, their samples
	shaded at its gradient pixels) */
	LT_DI_KEPT = 32,
	/* (the main draw's guides: the surfaces' materials the material
	pass's, lt_raster_materials, so its primary rays do not evaluate
	them again: lt/e1.frag's guides_write) */
	LT_DI_MATERIALS_DRAWN = 64,
};
/* the objects' own lamps this frame (xgpu_vulkan_lt_object_lamps) in the
table's last rows, from LT_OBJECT_LAMP_ROW (lt/e1.frag's OBJECT_LAMP_ROW),
4 texels a triangle: its first corner and the lamps' power share up to and
with it; its first edge and its area; its second edge and 1 where it glows
toward both sides (else 0, toward its normal); its radiance and its power's
share */
#define LT_OBJECT_LAMPS XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM
#define LT_OBJECT_LAMP_ROWS (LT_OBJECT_LAMPS * 4 / LT_TABLE_TEXELS)
#define LT_OBJECT_LAMP_ROW (LT_TABLE_HEIGHT - LT_OBJECT_LAMP_ROWS)
/* (before them, the frame before's lamps, which the denoiser's re-shade
draws: lt_object_lamp_halves, lt/e1.frag's lamp_texel) */
#define LT_OBJECT_LAMP_BEFORE_ROW (LT_OBJECT_LAMP_ROW - LT_OBJECT_LAMP_ROWS)
#define LT_EMITTER_TEXELS ((LT_OBJECT_LAMP_BEFORE_ROW - LT_EMITTER_ROW) * LT_TABLE_TEXELS)
#define LT_EMITTER_CELL_GROUPS 32
#define LT_EMITTER_CELL_TEXELS (LT_EMITTER_CELL_GROUPS / 2)
/* the grid's reach past the light sources (world units), and its least cell */
#define LT_EMITTER_MARGIN 24.0f
#define LT_EMITTER_CELL_LEAST 3.0f
_Static_assert(LT_OBJECT_LAMP_ROW == 16128, "lt/e1.frag's OBJECT_LAMP_ROW");
/* the forward table's rows past its two halves (xgpu_vulkan_lt_table_halves):
the objects' lamps for the denoiser's deterministic gradients
(lt/denoise_gradient.frag's LAMP_HALVES_ROW: lt_object_lamp_halves), a
header row (texel 0: this frame's count, the frame before's) then this
frame's lamps' rows and the frame before's, lt/e1.frag's layout */
#define LT_HALVES_LAMP_ROW (2 * LT_TABLE_ROWS)
#define LT_HALVES_HEIGHT (LT_HALVES_LAMP_ROW + 1 + 2 * LT_OBJECT_LAMP_ROWS)
_Static_assert(LT_HALVES_LAMP_ROW == 282 && LT_OBJECT_LAMP_ROWS == 256, "lt/denoise_gradient.frag's LAMP_HALVES_ROW");
_Static_assert(LT_EMITTER_CELL_GROUPS == 32 && LT_EMITTER_CELL_TEXELS % LT_TABLE_TEXELS == 0 && LT_EMITTER_ROW == 136,
	"the light sources' rows as lt/e1.frag reads them (EMITTER_ROW, EMITTER_CELL_GROUPS)");
_Static_assert(LT_TABLE_TEXELS == XGPU_SPIRV_LT_TABLE_TEXELS && LT_SUN_ROW == XGPU_SPIRV_LT_SUN_ROW &&
	LT_SUNS == XGPU_SPIRV_LT_SUNS && LT_FLASHLIGHT_ROW == XGPU_SPIRV_LT_FLASHLIGHT_ROW &&
	LT_LAMP_ROW == XGPU_SPIRV_LT_LAMP_ROW && LT_LAMPS == XGPU_SPIRV_LT_LAMPS &&
	LT_TABLE_ROWS == XGPU_SPIRV_LT_TABLE_ROWS, "the light table as the forward receivers read it (xgpu_spirv.h)");
#define LT_ONLY_IDS 8
/* a level lit live: the radiosity tool's unit (lt_light_colour.h's
LT_TOOL_K, 1 / pi; its records carry it; these for HALO_LT_REAL_SKY=1 on a
recording made before) */
#define LT_REAL_SUN_POWER_SCALE 0.31830989f
#define LT_REAL_FILL_POWER_SCALE 0.31830989f
#define LT_REAL_AMBIENT_POWER_SCALE 0.31830989f

/* HALO_LT_REAL_SKY=1 (checking): a recording's suns lit live */
static int lt_real_replay(void)
{
	static int on = -1;

	if (on < 0)
		on = getenv("HALO_LT_REAL_SKY") && atoi(getenv("HALO_LT_REAL_SKY")) == 1;
	return on;
}
enum
{
	LT_KIND_SKIP = XGPU_SPIRV_LT_KIND_CLASSIC,
	/* (the block's row of the view's shadowed flashlight: not the pass's
	block row, lit from LT_FLASHLIGHT_ROW) */
	LT_KIND_FLASHLIGHT = XGPU_SPIRV_LT_KIND_FLASHLIGHT,
	/* (the pass's kinds from 0: lt/e1.frag's POINT, SPOT, PANEL, DIRECTIONAL) */
	LT_KIND_POINT = 0,
	LT_KIND_SPOT,
	LT_KIND_PANEL,
	LT_KIND_DIRECTIONAL,
};
/* (without a light list: the emitters' radii as lt_lights.c gives them) */
_Static_assert(LT_KIND_POINT == 0 && LT_KIND_SPOT == 1 && LT_KIND_PANEL == 2 && LT_KIND_DIRECTIONAL == 3,
	"the kinds as lt/e1.frag numbers them");
#define LT_DISK_SCALE 0.05f
#define LT_DISK_LEAST 0.1f
#define LT_DISK_MOST 0.5f

static struct
{
	int mode, made, failed, said, prepared;
	/* the gels the pass projects (xgpu_vulkan_rt_gels: each entry's texture
	slot, 0 none), the table frame each was last named in, and that frame's
	count; whether too many were named at once (said once) */
	uint32_t gels[XGPU_VULKAN_RT_GELS];
	unsigned long gel_named[XGPU_VULKAN_RT_GELS], gel_frame;
	int gels_full_said;
	VkShaderModule vertex, fragment;
	VkSampler sampler;
	struct xgpu_vulkan_pipeline_description pass, copy;
	/* the means in turn (this frame's, the last), the last frame's inputs,
	the dump's halves */
	struct xgpu_vulkan_image *means[2], *previous, *dump;
	/* the last frame's inputs are the stream's inputs image itself, kept
	rather than copied (xgpu_vulkan_lt_inputs_next): from the pass's end
	until the pre-pass's next BEGIN, previous is that image, still the
	stream's, and spare the one previous was, ours, which the stream then
	takes to draw the next frame's inputs into, previous ours from then on
	(NULL: none handed over, previous ours) */
	struct xgpu_vulkan_image *spare;
	/* the pre-pass's twins' guides (xgpu_vulkan_stream.c; xgpu_spirv.h's C1) */
	struct xgpu_vulkan_image *guides;
	int current, previous_valid;
	/* the light last frame (its lamp), for the count's starts */
	int had_light;
	float last_lamp[3];
	unsigned long since_start;
	unsigned char dumps[LT_DUMPS];
	int dumps_read;
	/* (HALO_LT_E1=denoise: this frame's light, for the denoiser's re-shade) */
	struct lt_params reshade_params;
	/* W2: the light table (its image, its texels), the reservoirs in
	turn, the light after the suns' share (what the surfaces read); each
	row's light's id this frame and the last (0 none), the rows' count */
	struct xgpu_vulkan_image *table, *reservoirs[2], *final;
	/* (the lighting at a reduced resolution, lt_scaled: the pre-pass's
	inputs and guides at the lighting's pixels, the light the surfaces read
	at the output's; the light the pass bound last; the kernels) */
	struct xgpu_vulkan_image *low_inputs, *low_guides, *full, *bound;
	struct xgpu_vulkan_pipeline_description scale_down, scale_up, scale_down_material;
	/* (the compose, M3: its pipeline for the window's colour format last drawn) */
	struct xgpu_vulkan_pipeline_description compose;
	/* (the fog screen the compose applies: xgpu_vulkan_lt_fog_screen) */
	struct xgpu_vulkan_lt_fog_screen fog_screen;
	/* (the material pass's targets at the lighting's pixels, and whether
	this frame's: lt_scaled) */
	struct xgpu_vulkan_image *low_materials[3];
	int low_materials_valid;
	int material_rays;
	int scale, scale_said;
	/* the output's window corners (its pixels), the pass's own where it lights
	at the output's resolution: the light grid's view row (the surfaces read
	it by their gl_FragCoord, xgpu_vulkan_lt_indirect.c) */
	int32_t output_corners[4];
	/* (the forward table: this frame's rows, the flashlight's among them,
	then the frame before's: the one light model's forward receivers' and
	the denoiser's deterministic gradients', xgpu_vulkan_lt_table_halves) */
	struct xgpu_vulkan_image *forward_table;
	/* (each row's light is one the game placed on the first-person
	weapon (XGPU_LT_LIGHT_FIRST_PERSON): the forward table's texel 7's y) */
	unsigned char first_person[LT_TABLE_ROWS];
	int handled;
	float texels[LT_TABLE_ROWS][LT_TABLE_TEXELS][4];
	/* (the frame before's, kept below this frame's in the table's image
	(rows from LT_TABLE_ROWS): the denoiser's deterministic gradients,
	xgpu_vulkan_lt_table_halves) */
	float previous_texels[LT_TABLE_ROWS][LT_TABLE_TEXELS][4];
	int previous_rows;
	uint32_t ids[2][LT_TABLE_ROWS][2];
	int rows[2], ids_current, reservoir_current, reservoirs_valid;
	/* (the stream's frame, the pre-pass's history[1]: HALO_LT_TABLE_LOG's) */
	unsigned long ids_frame;
	/* the settings (read again on each reload: a kept replay's request,
	lt_settings): HALO_LT_ONLY, _HEROES, _RESTIR, _SUN, _KIND_OFF, _DROP,
	_TABLE_LOG, _E1_UNSHADOWED, _SKY_LIGHT */
	int settings_read, only, heroes_on, restir_on, sun_on, reuse_on, only_ids, emitter_reservoirs_valid;
	int table_log, unshadowed;
	/* (HALO_LT_SKY_LIGHT: the drawn sky the scene's sky light, lt_sky_stand_in;
	0 comparing, the tag's dome and fills in its place) */
	int sky_light;
	/* (HALO_LT_MASK's, the workbench's light by term: LT_MASK_*) */
	int mask;
	uint32_t only_id[LT_ONLY_IDS];
	/* (HALO_LT_KIND_OFF: the kinds left out, their lights' power none) */
	int kind_off[6];
	int drop_kind;
	uint32_t drop_id;
	/* the last pass lit its level live by the sky's traced lights, the
	view in a cluster that sees the sky (the camera's contrast,
	xgpu_vulkan_lt_live; not where the level's light sources solved from
	its own lightmap are the light alone: their fit is the bake's light
	already, its spread in it) */
	int live;
	/* the light sources' tables (lt_emitter_tables): the set's number they
	are of (0 none), the one in the table's image, its parameters, whether
	the set is solved (the level lit live) */
	int emitter_version, emitter_uploaded, emitter_seen;
	struct xgpu_vulkan_image *emitter_visibility;
	float emitter_grid[4];
	int32_t emitter_counts[4], emitter_bases[4];
	int emitter_solved;
	/* the unified direct light (the default; HALO_LT_DI=old off, lt_di_*): on, its
	kernel and pipeline, the grid's image (drawn, then copied into the
	table), whether its reservoirs are this one's; the reservoirs the frame
	before drew (lt.reservoirs' index, -1 none), which the re-shade shades */
	int di_on, di_prepared, di_reservoirs_valid, di_reshade_reservoir;
	VkShaderModule di_fragment, di_reservoir_fragment, di_level_fragment, di_ris_fragment;
	struct xgpu_vulkan_pipeline_description di_pass, di_reservoir_pass;
	struct xgpu_vulkan_image *di_grid_image;
	/* the denoisers' guides (HALO_LT_GUIDES, xgpu_vulkan_lt.h): on, the one
	HALO_LT_GUIDE_VIEW shows (-1 none) and how; the main draw's (the direct
	diffuse light), its pipelines with it, the ones this frame
	drew (XGPU_VULKAN_LT_GUIDE_* bits), the lighting's corners; the view's
	raw copy (RGBA16F, the replay's "guide_<name>" view) */
	int guides_on, guide_view, guide_show;
	struct xgpu_vulkan_image *guide_images[LT_MAIN_GUIDES], *guide_raw;
	struct xgpu_vulkan_pipeline_description pass_guides, di_guides;
	/* (the main draw with RIS, lt_pass_draw's choice; the level's light
	sources' reservoirs) */
	struct xgpu_vulkan_pipeline_description di_ris_pass, di_ris_guides, di_level_pass;
	/* (the main draw's two raygen kernels where the device runs them, NULL
	elsewhere, and the shading's records for the rays' kernel: lt_di_wave) */
	VkShaderModule di_shade, di_trace;
	/* (the reservoirs' draws launched as raygen kernels, the level's light
	sources' and the rest, where the device runs them: lt_reservoir_draw) */
	VkShaderModule di_level_launch, di_reservoir_launch;
	/* (HALO_LT_STORE=1: the structure's pixels' level light the light
	store's direct layer, lt/di.glsl's STORE_DIRECT: its kernels for the
	main draw, the level's reservoirs and the shading, and the plain ones,
	the passes and the kernels above the chosen ones: lt_di_store_select) */
	int di_store;
	VkShaderModule di_plain[5], di_stored[5];
	struct xgpu_vulkan_image *di_records;
	uint32_t guides_valid;
	int32_t guide_corners[4];
} lt = { -1 };

const char *const xgpu_vulkan_lt_guide_names[XGPU_VULKAN_LT_GUIDES] = { "direct_diffuse", "direct_specular",
	"indirect_diffuse", "indirect_specular", "normal_roughness", "depth", "motion", "diffuse_albedo", "specular_albedo",
	"emission", "color" };

void xgpu_vulkan_lt_guides(struct xgpu_vulkan_image *guides)
{
	lt.guides = guides;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_guides_image(void)
{
	return lt.guides;
}

struct xgpu_vulkan_image *xgpu_vulkan_lt_table_halves(int32_t lights[4])
{
	lights[0] = lt.forward_table ? lt.rows[lt.ids_current] : 0;
	lights[1] = lt.forward_table ? lt.previous_rows : 0;
	lights[2] = LT_TABLE_ROWS;
	lights[3] = XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE;
	return lt.forward_table;
}

int xgpu_vulkan_lt_live(void)
{
	/* (lt2 lights the level live always: no lightmap) */
	if (xgpu_vulkan_lt2_on())
		return xgpu_vulkan_lt_mode() != 0;
	return xgpu_vulkan_lt_mode() && lt.live;
}

int xgpu_vulkan_lt_mode(void)
{
	/* (-1 not read; -2 not given: the stream's, the game's light lists) */
	if (lt.mode == -1)
	{
		const char *given = getenv("HALO_LT_E1");

		lt.mode = -2;
		if (given && *given)
		{
			lt.mode = XGPU_VULKAN_LT_OFF;
			if (strcmp(given, "off") && strcmp(given, "0") && strcmp(given, "false"))
				lt.mode = !strcmp(given, "raw") ? XGPU_VULKAN_LT_RAW : !strcmp(given, "accumulate") ?
					XGPU_VULKAN_LT_ACCUMULATE : !strcmp(given, "denoise") ? XGPU_VULKAN_LT_DENOISE : XGPU_VULKAN_LT_E2;
			if (lt.mode)
				host_logf(HOST_LOG_INFO, "vulkan: light transport E1: \"%s\" (the flashlight's direct light traced, %s)",
					given, lt.mode == XGPU_VULKAN_LT_RAW ? "1 spp, no history" : lt.mode == XGPU_VULKAN_LT_DENOISE ?
					"1 spp, through the denoiser (xgpu_vulkan_denoise.c)" : lt.mode == XGPU_VULKAN_LT_E2 ?
					"1 spp, counted up to 64 frames" : "counted up to 2^20 frames");
		}
	}
	/* (not given: display.ray_traced_lighting's, as the game's light lists
	say, the shipping configuration: the denoised pass) */
	if (lt.mode == -2)
		return xgpu_vulkan_lt_lights_on() ? XGPU_VULKAN_LT_DENOISE : XGPU_VULKAN_LT_OFF;
	return lt.mode;
}

/* HALO_LT_E1_DUMP's frames, read once */
static void lt_dumps_read(void)
{
	const char *given = getenv("HALO_LT_E1_DUMP");

	lt.dumps_read = 1;
	while (given && *given)
	{
		char *end;
		long low = strtol(given, &end, 10), high = low, frame;

		if (end == given)
			break;
		given = end;
		if (*given == '-')
		{
			high = strtol(given + 1, &end, 10);
			given = end;
		}
		for (frame = low; frame <= high && frame < LT_DUMPS; frame++)
			if (frame >= 0)
				lt.dumps[frame] = 1;
		while (*given == ',' || *given == ' ')
			given++;
	}
}

/* ---------- debug: the kernels from files (HALO_LT_SHADER_DIR; the replay's
"reload", docs/replay_protocol.md). Off unless the folder is given: a
kernel's SPIR-V is read from <folder>/<source>.spv (tools/vulkan_lt_shaders.py
--spv <folder>) where that file is there, else the built-in words; a reload
(any thread, between frames) makes the pass again from them at its next
draw, its count started again. */

static char lt_shader_folder[1024];
static int lt_shader_folder_read, lt_reload_asked;
/* (the reloads that named a folder, or the built-in kernels: lt2's kernels
made again from them, xgpu_vulkan_lt_shaders_reloads) */
static unsigned lt_kernels_reloads;
/* (the HALO_LT_* settings' generation: a reload's, so that the pass, the
bounce and the denoiser read them again; the replay's "rt_set") */
static unsigned lt_settings_generation = 1;
/* (the replay's reloads alone: the stream's lights let go of as at its
start, xgpu_vulkan_lt_restart_generation; never a live tuning's) */
static unsigned lt_restart_generation = 1;

unsigned xgpu_vulkan_lt_restart_generation(void)
{
	return __atomic_load_n(&lt_restart_generation, __ATOMIC_ACQUIRE);
}

void xgpu_vulkan_lt_settings_set(void)
{
	__atomic_add_fetch(&lt_settings_generation, 1, __ATOMIC_ACQ_REL);
}

void xgpu_vulkan_lt_kernels_reload(const char *folder)
{
	snprintf(lt_shader_folder, sizeof(lt_shader_folder), "%s", folder ? folder : "");
	lt_shader_folder_read = 1;
	__atomic_add_fetch(&lt_kernels_reloads, 1, __ATOMIC_ACQ_REL);
	/* (the old pass made again only where it is the one drawn: under lt2 its
	pipelines are not, and remaking them stalls the frame for seconds; lt2's
	kernels and the compose's are remade where their words changed) */
	if (!xgpu_vulkan_lt2_on())
		__atomic_store_n(&lt_reload_asked, 1, __ATOMIC_RELEASE);
}

unsigned xgpu_vulkan_lt_settings_generation(void)
{
	return __atomic_load_n(&lt_settings_generation, __ATOMIC_ACQUIRE);
}

void xgpu_vulkan_lt_shaders_reload(const char *folder)
{
	if (folder)
	{
		snprintf(lt_shader_folder, sizeof(lt_shader_folder), "%s", folder);
		lt_shader_folder_read = 1;
		__atomic_add_fetch(&lt_kernels_reloads, 1, __ATOMIC_ACQ_REL);
	}
	__atomic_add_fetch(&lt_settings_generation, 1, __ATOMIC_ACQ_REL);
	__atomic_add_fetch(&lt_restart_generation, 1, __ATOMIC_ACQ_REL);
	/* (the game's light lists let go too: until the stream's first list
	comes again the pass is off, as it was at the start; otherwise the frames
	before it, a menu's, are lit by the pass, and the histories it starts
	with are theirs) */
	xgpu_vulkan_lt_lights_reset();
	__atomic_store_n(&lt_reload_asked, 1, __ATOMIC_RELEASE);
}

unsigned xgpu_vulkan_lt_shaders_reloads(void)
{
	return __atomic_load_n(&lt_kernels_reloads, __ATOMIC_ACQUIRE);
}

/* the kernels made and their sources' names (string constants), for
xgpu_vulkan_lt_kernel_name: a source's latest module (a reload's, which is
the module before where its words are the same). One entry a source, so a
reload from HALO_LT_SHADER_DIR never runs out of room, and a module no
longer any source's has no name */
#define LT_NAMED 64
static struct
{
	VkShaderModule module;
	const char *source;
} lt_named[LT_NAMED];

static VkShaderModule lt_shader(const char *source, const uint32_t *words, size_t count);
static VkShaderModule lt_shader_from(const char *source, const uint32_t *words, size_t count, int folder);
static int lt_rq_proceed_first(void);

/* (lt2's kernels, built in beside this pass's: tools/vulkan_lt_shaders.py's
LT2_KERNELS, lt2_kernels[]; HALO_LT_SHADER_DIR's as this pass's) */
int xgpu_vulkan_lt2_kernel_words(const char *source, const uint32_t **words, size_t *count)
{
	int k;

	for (k = 0; lt2_kernels[k].source; k++)
		if (!strcmp(lt2_kernels[k].source, source))
		{
			*words = lt2_kernels[k].words;
			*count = lt2_kernels[k].count;
			return 1;
		}
	*words = NULL;
	*count = 0;
	return 0;
}

static VkShaderModule lt2_kernel_from(const char *source, int folder)
{
	int k;

	for (k = 0; lt2_kernels[k].source; k++)
		if (!strcmp(lt2_kernels[k].source, source))
			return lt_rq_proceed_first() ? lt_shader_from(lt2_kernels[k].source, lt2_kernels[k].radv,
				lt2_kernels[k].radv_count, folder) :
				lt_shader_from(lt2_kernels[k].source, lt2_kernels[k].words, lt2_kernels[k].count, folder);
	return VK_NULL_HANDLE;
}

VkShaderModule xgpu_vulkan_lt2_kernel(const char *source)
{
	return lt2_kernel_from(source, 1);
}

VkShaderModule xgpu_vulkan_lt2_kernel_built_in(const char *source)
{
	return lt2_kernel_from(source, 0);
}

/* the kernels a reload's folder holds, said in one line (debug.agent_link's
"reload"): lt2's and the compose's and the pass's main ones, each whose
<source>.spv is there read and made into a module, or not (its built-in
one kept); the rest built in */
void xgpu_vulkan_lt_shaders_report(void)
{
	static const char *const own[] = { "compose.frag", "e1.frag", "e1.vert" };
	char loaded[1024], failed[512];
	int k, files = 0, failures = 0, total = 0;

	loaded[0] = failed[0] = 0;
	for (k = -(int)(sizeof(own) / sizeof(own[0])); k < 0 || lt2_kernels[k].source; k++)
	{
		const char *source = k < 0 ? own[k + (int)(sizeof(own) / sizeof(own[0]))] : lt2_kernels[k].source;
		char path[1100];
		uint32_t *words = NULL;
		FILE *file;
		long size;
		VkShaderModule module = VK_NULL_HANDLE;

		total++;
		if (!*lt_shader_folder)
			continue;
		snprintf(path, sizeof(path), "%s/%s.spv", lt_shader_folder, source);
		file = fopen(path, "rb");
		if (!file)
			continue;
		if (!fseek(file, 0, SEEK_END) && (size = ftell(file)) >= 20 && !(size & 3) && !fseek(file, 0, SEEK_SET) &&
			(words = malloc((size_t)size)) && fread(words, 1, (size_t)size, file) == (size_t)size &&
			words[0] == 0x07230203u)
			module = xgpu_vulkan_shader(words, (size_t)size / 4);
		fclose(file);
		free(words);
		if (module)
		{
			files++;
			snprintf(loaded + strlen(loaded), sizeof(loaded) - strlen(loaded), "%s%s", files > 1 ? ", " : "", source);
		}
		else
		{
			failures++;
			snprintf(failed + strlen(failed), sizeof(failed) - strlen(failed), "%s%s", failures > 1 ? ", " : "", source);
		}
	}
	host_logf(HOST_LOG_INFO, "vulkan: kernels reloaded from %s: %d of %d from files%s%s%s; %d failed to load%s%s%s "
		"(their built-in kernels kept); the rest built in", *lt_shader_folder ? lt_shader_folder : "(the build's own)",
		files, total, files ? " (" : "", loaded, files ? ")" : "", failures, failures ? " (" : "", failed,
		failures ? ")" : "");
}

static VkShaderModule lt_shader(const char *source, const uint32_t *words, size_t count)
{
	return lt_shader_from(source, words, count, 1);
}

static VkShaderModule lt_shader_from(const char *source, const uint32_t *words, size_t count, int folder)
{
	VkShaderModule module;
	const uint32_t *built_in = words;
	size_t built_in_count = count;
	uint32_t *read = NULL;
	char path[1100];
	FILE *file;
	long size;
	size_t named;

	if (!lt_shader_folder_read)
	{
		const char *given = getenv("HALO_LT_SHADER_DIR");

		snprintf(lt_shader_folder, sizeof(lt_shader_folder), "%s", given ? given : "");
		lt_shader_folder_read = 1;
	}
	snprintf(path, sizeof(path), "%s/%s.spv", lt_shader_folder, source);
	file = folder && *lt_shader_folder ? fopen(path, "rb") : NULL;
	if (file && !fseek(file, 0, SEEK_END) && (size = ftell(file)) >= 20 && !(size & 3) && !fseek(file, 0, SEEK_SET) &&
		(read = malloc((size_t)size)) && fread(read, 1, (size_t)size, file) == (size_t)size && read[0] == 0x07230203u)
	{
		words = read;
		count = (size_t)size / 4;
		host_logf(HOST_LOG_WARN, "vulkan: light transport: %s from %s (%zu words)", source, path, count);
	}
	else if (folder && *lt_shader_folder)
		host_logf(HOST_LOG_WARN, "vulkan: light transport: %s built in (no SPIR-V at %s)", source, path);
	if (file)
		fclose(file);
	module = xgpu_vulkan_shader(words, count);
	/* (a file's that cannot be made: the built-in one kept) */
	if (!module && read)
	{
		host_logf(HOST_LOG_WARN, "vulkan: light transport: %s from %s failed to load: built in", source, path);
		module = xgpu_vulkan_shader(built_in, built_in_count);
	}
	free(read);
	/* (its name kept: xgpu_vulkan_lt_kernel_name) */
	for (named = 0; module && named < LT_NAMED; named++)
		if (!lt_named[named].source || !strcmp(lt_named[named].source, source))
		{
			lt_named[named].module = module;
			lt_named[named].source = source;
			break;
		}
	return module;
}

/* the made kernels' generation: a reload's next */
static unsigned lt_generation = 1;

unsigned xgpu_vulkan_lt_kernels_generation(void)
{
	return lt_generation;
}

/* a ray-query kernel's words: its RADV set's (tools/vulkan_lt_shaders.py's RADV_KERNELS, <name>_radv: lt/e1.frag's
RAY_WALK with its proceed ahead of its initialize) where the device's driver is RADV (the capabilities'
ray_query_proceed_first), as RADV (Mesa 26.3.1, still so in its main) reads a query's initialize after it has
lowered and freed it, when it lowers the query's next proceed (src/amd/vulkan/nir/radv_nir_lower_ray_queries.c,
lower_rq_proceed's vars->initialize), which crashed the pipeline compilers; the plain set's elsewhere (NVIDIA's
4090 faults on the RADV set's walks, Xid 13) */
#define LT_RQ_KERNEL(source, name) { source, name, sizeof(name) / sizeof(uint32_t), name##_radv, \
	sizeof(name##_radv) / sizeof(uint32_t) }

static int lt_rq_proceed_first(void)
{
	struct xgpu_vulkan_capabilities capabilities;

	xgpu_vulkan_capabilities(&capabilities);
	return capabilities.ray_query_proceed_first;
}

VkShaderModule xgpu_vulkan_lt_kernel(const char *source)
{
	static const struct
	{
		const char *source;
		const uint32_t *words;
		size_t count;
		/* (a ray-query kernel's RADV set: LT_RQ_KERNEL) */
		const uint32_t *radv_words;
		size_t radv_count;
	} kernels[] = {
		{ "e1.vert", lt_e1_vertex_spirv, sizeof(lt_e1_vertex_spirv) / sizeof(uint32_t) },
		{ "denoise_gradient.frag", lt_denoise_gradient_spirv, sizeof(lt_denoise_gradient_spirv) / sizeof(uint32_t) },
		{ "denoise_temporal.frag", lt_denoise_temporal_spirv, sizeof(lt_denoise_temporal_spirv) / sizeof(uint32_t) },
		/* (the workbench's view of it: xgpu_vulkan_denoise.c's HALO_LT_DENOISE_PROBE) */
		{ "denoise_temporal_probe.frag", lt_denoise_temporal_probe_spirv,
			sizeof(lt_denoise_temporal_probe_spirv) / sizeof(uint32_t) },
		{ "denoise_atrous.frag", lt_denoise_atrous_spirv, sizeof(lt_denoise_atrous_spirv) / sizeof(uint32_t) },
		{ "denoise_atrous_pair.frag", lt_denoise_atrous_pair_spirv,
			sizeof(lt_denoise_atrous_pair_spirv) / sizeof(uint32_t) },
		{ "denoise_atrous_final.frag", lt_denoise_atrous_final_spirv,
			sizeof(lt_denoise_atrous_final_spirv) / sizeof(uint32_t) },
		{ "denoise_guide.frag", lt_denoise_guide_spirv, sizeof(lt_denoise_guide_spirv) / sizeof(uint32_t) },
		{ "denoise_guide_fold.frag", lt_denoise_guide_fold_spirv, sizeof(lt_denoise_guide_fold_spirv) / sizeof(uint32_t) },
		/* (the indirect light and reflections: xgpu_vulkan_lt_indirect.c) */
		LT_RQ_KERNEL("e1_indirect.frag", lt_indirect_spirv),
		/* (its modes that light hits, a kernel each: lt/indirect.glsl's LT_PART_*) */
		LT_RQ_KERNEL("e1_indirect_grid.frag", lt_indirect_grid_spirv),
		LT_RQ_KERNEL("e1_indirect_bounce.frag", lt_indirect_bounce_spirv),
		/* (the bounce as a raygen kernel: lt/indirect.glsl's LT_RAYGEN) */
		LT_RQ_KERNEL("e1_indirect_bounce.rgen", lt_indirect_bounce_raygen_spirv),
		LT_RQ_KERNEL("e1_indirect_specular.frag", lt_indirect_specular_spirv),
		LT_RQ_KERNEL("e1_indirect_cache.frag", lt_indirect_cache_spirv),
		LT_RQ_KERNEL("e1_indirect_cache_atomic.frag", lt_indirect_cache_atomic_spirv),
		/* (the bounce, the reflections and the grid reading the light store: lt/indirect.glsl's STORE_READ) */
		LT_RQ_KERNEL("e1_indirect_grid_store.frag", lt_indirect_grid_store_spirv),
		LT_RQ_KERNEL("e1_indirect_bounce_store.frag", lt_indirect_bounce_store_spirv),
		LT_RQ_KERNEL("e1_indirect_specular_store.frag", lt_indirect_specular_store_spirv),
		LT_RQ_KERNEL("e1_indirect_grid_store.rgen", lt_indirect_grid_store_raygen_spirv),
		LT_RQ_KERNEL("e1_indirect_bounce_store.rgen", lt_indirect_bounce_store_raygen_spirv),
		LT_RQ_KERNEL("e1_indirect_specular_store.rgen", lt_indirect_specular_store_raygen_spirv),
		/* (the ReSTIR GI combine reading the store's pixels' bounce: lt/indirect.glsl's STORE_COMBINE) */
		LT_RQ_KERNEL("e1_indirect_combine_store.frag", lt_indirect_combine_store_spirv),
		/* (the cache's update for the others where the light store is on: lt/indirect.glsl's STORE_SPLIT) */
		LT_RQ_KERNEL("e1_indirect_cache_split.frag", lt_indirect_cache_split_spirv),
		LT_RQ_KERNEL("e1_indirect_cache_split_atomic.frag", lt_indirect_cache_split_atomic_spirv),
		/* (the cache's update for the light store's paths: lt/indirect.glsl's STORE_PATHS) */
		LT_RQ_KERNEL("e1_indirect_cache_paths.frag", lt_indirect_cache_paths_spirv),
		LT_RQ_KERNEL("e1_indirect_cache_paths_atomic.frag", lt_indirect_cache_paths_atomic_spirv),
		/* (the light store's samples: lt/store_bake.glsl) */
		LT_RQ_KERNEL("e1_indirect_store.frag", lt_indirect_store_spirv),
		/* (the same with the old samplers at their hits, HALO_LT_DI=old's: lt/di.glsl's di_hit_on, LT_HIT_OLD) */
		LT_RQ_KERNEL("e1_indirect_grid_old.frag", lt_indirect_grid_old_spirv),
		LT_RQ_KERNEL("e1_indirect_bounce_old.frag", lt_indirect_bounce_old_spirv),
		LT_RQ_KERNEL("e1_indirect_specular_old.frag", lt_indirect_specular_old_spirv),
		LT_RQ_KERNEL("e1_indirect_cache_old.frag", lt_indirect_cache_old_spirv),
		/* (the grid and the reflections as raygen kernels: xgpu_vulkan_lt_indirect.c's indirect_launch) */
		LT_RQ_KERNEL("e1_indirect_grid.rgen", lt_indirect_grid_raygen_spirv),
		LT_RQ_KERNEL("e1_indirect_specular.rgen", lt_indirect_specular_raygen_spirv),
		/* (the grid's work lists: lt/indirect.glsl's LT_GRID_MARK and
		LT_GRID_LIST, xgpu_vulkan_lt_indirect.c's indirect_grid_listed) */
		LT_RQ_KERNEL("e1_indirect_grid_mark.rgen", lt_indirect_grid_mark_spirv),
		LT_RQ_KERNEL("e1_indirect_grid_list.rgen", lt_indirect_grid_list_spirv),
		LT_RQ_KERNEL("e1_indirect_grid_store_list.rgen", lt_indirect_grid_store_list_spirv),
		/* (the unified direct light: lt/di.glsl) */
		LT_RQ_KERNEL("e1_di.frag", lt_e1_di_spirv),
		/* (its reservoirs' draws: lt/di.glsl's LT_DI_RESERVOIR) */
		LT_RQ_KERNEL("e1_di_reservoir.frag", lt_e1_di_reservoir_spirv),
		/* (the level's light sources' reservoirs alone; the main draw with
		RIS: lt/di.glsl's LT_DI_LEVEL, LT_DI_RIS) */
		LT_RQ_KERNEL("e1_di_reservoir_level.frag", lt_e1_di_reservoir_level_spirv),
		LT_RQ_KERNEL("e1_di_ris.frag", lt_e1_di_ris_spirv),
		/* (its reservoirs' draws launched as raygen kernels: lt/di.glsl's
		LT_DI_LAUNCH, lt_reservoir_draw) */
		LT_RQ_KERNEL("e1_di_reservoir.rgen", lt_e1_di_reservoir_raygen_spirv),
		LT_RQ_KERNEL("e1_di_reservoir_level.rgen", lt_e1_di_reservoir_level_raygen_spirv),
		/* (its main draw as two raygen kernels, its shading and its rays:
		lt/di.glsl's LT_DI_SHADE, LT_DI_TRACE, lt_di_wave) */
		LT_RQ_KERNEL("e1_di_shade.rgen", lt_e1_di_shade_spirv),
		LT_RQ_KERNEL("e1_di_trace.rgen", lt_e1_di_trace_spirv),
		/* (the same reading the light store's direct layer: lt/di.glsl's
		STORE_DIRECT, lt_di_store_select) */
		LT_RQ_KERNEL("e1_di_store.frag", lt_e1_di_store_spirv),
		LT_RQ_KERNEL("e1_di_reservoir_level_store.frag", lt_e1_di_reservoir_level_store_spirv),
		LT_RQ_KERNEL("e1_di_reservoir_level_store.rgen", lt_e1_di_reservoir_level_store_raygen_spirv),
		LT_RQ_KERNEL("e1_di_shade_store.rgen", lt_e1_di_shade_store_spirv),
		/* (the lighting at a reduced resolution: lt_scaled) */
		{ "scale_down.frag", lt_scale_down_spirv, sizeof(lt_scale_down_spirv) / sizeof(uint32_t) },
		{ "scale_up.frag", lt_scale_up_spirv, sizeof(lt_scale_up_spirv) / sizeof(uint32_t) },
		{ "scale_down_material.frag", lt_scale_down_material_spirv,
			sizeof(lt_scale_down_material_spirv) / sizeof(uint32_t) },
		/* (the engine's material pass: xgpu_vulkan_stream.c's material_draw) */
		{ "material_draw.frag", lt_material_draw_spirv, sizeof(lt_material_draw_spirv) / sizeof(uint32_t) },
		{ "material_draw_model.frag", lt_material_draw_model_spirv,
			sizeof(lt_material_draw_model_spirv) / sizeof(uint32_t) },
		/* (the light applied once: xgpu_vulkan_lt_compose) */
		{ "compose.frag", lt_compose_spirv, sizeof(lt_compose_spirv) / sizeof(uint32_t) },
		/* (the sky map: xgpu_vulkan_lt_sky.c) */
		{ "sky.frag", lt_sky_spirv, sizeof(lt_sky_spirv) / sizeof(uint32_t) },
		/* (the alpha-tested triangles' opacity micromaps: xgpu_vulkan_rt.c's rt_omm_*) */
		{ "omm.comp", lt_omm_spirv, sizeof(lt_omm_spirv) / sizeof(uint32_t) },
		{ "omm_windows.comp", lt_omm_windows_spirv, sizeof(lt_omm_windows_spirv) / sizeof(uint32_t) },
		/* (the ray-traced scene's instances written on the GPU: xgpu_vulkan_rt.c's rt_instances_*) */
		{ "instances.comp", lt_instances_spirv, sizeof(lt_instances_spirv) / sizeof(uint32_t) },
		/* (the light tree's emitters' list: xgpu_vulkan_rt.c's rt_emitters_gpu_make) */
		{ "emitters.comp", lt_emitters_spirv, sizeof(lt_emitters_spirv) / sizeof(uint32_t) },
	};
	size_t index;

	for (index = 0; index < sizeof(kernels) / sizeof(kernels[0]); index++)
		if (!strcmp(kernels[index].source, source))
			return kernels[index].radv_words && lt_rq_proceed_first() ?
				lt_shader(kernels[index].source, kernels[index].radv_words, kernels[index].radv_count) :
				lt_shader(kernels[index].source, kernels[index].words, kernels[index].count);
	return VK_NULL_HANDLE;
}

const char *xgpu_vulkan_lt_kernel_name(VkShaderModule module)
{
	size_t named;

	for (named = 0; module && named < LT_NAMED && lt_named[named].source; named++)
		if (lt_named[named].module == module)
			return lt_named[named].source;
	return NULL;
}

/* the frame's work (xgpu_vulkan_lt_work_note/_launch), and the last whole
frame's: kept as their fields and formatted only when the list is read
(xgpu_vulkan_lt_work), since a line formatted for every light-pass draw was
a share of the render thread nobody read. The text is cut at LT_WORK_BYTES
as before, so no more entries are kept than the shortest line
("? launch 0,0,0,0 c0,0,0,0\n") could fill it with */
#define LT_WORK_BYTES 16384
#define LT_WORK_ENTRIES (LT_WORK_BYTES / (sizeof("? launch 0,0,0,0 c0,0,0,0\n") - 1))
struct lt_work_entry
{
	/* (the kernel's name, a string constant: xgpu_vulkan_lt_kernel_name) */
	const char *name;
	int32_t rectangle[4], control[4];
	/* (a draw's formats: colour, motion, the first three extra targets'; a
	launch has none) */
	uint8_t launch, formats[5];
};
static struct lt_work_entry lt_work_now[LT_WORK_ENTRIES], lt_work_last[LT_WORK_ENTRIES];
static size_t lt_work_used, lt_work_last_used;
static char lt_work_text[LT_WORK_BYTES];

void xgpu_vulkan_lt_work_note(const struct xgpu_vulkan_pipeline_description *pipeline, const int32_t rectangle[4],
	const int32_t control[4])
{
	struct lt_work_entry *entry;

	if (lt_work_used >= LT_WORK_ENTRIES)
		return;
	entry = &lt_work_now[lt_work_used++];
	entry->name = xgpu_vulkan_lt_kernel_name(pipeline->pixel_shader);
	memcpy(entry->rectangle, rectangle, sizeof(entry->rectangle));
	memcpy(entry->control, control, sizeof(entry->control));
	entry->launch = 0;
	entry->formats[0] = pipeline->color_format;
	entry->formats[1] = pipeline->motion_format;
	entry->formats[2] = pipeline->extra_formats[0];
	entry->formats[3] = pipeline->extra_formats[1];
	entry->formats[4] = pipeline->extra_formats[2];
}

void xgpu_vulkan_lt_work_launch(VkShaderModule raygen, const int32_t origin[2], uint32_t width, uint32_t height,
	const int32_t control[4])
{
	struct lt_work_entry *entry;

	if (lt_work_used >= LT_WORK_ENTRIES)
		return;
	entry = &lt_work_now[lt_work_used++];
	entry->name = xgpu_vulkan_lt_kernel_name(raygen);
	entry->rectangle[0] = origin[0];
	entry->rectangle[1] = origin[1];
	entry->rectangle[2] = origin[0] + (int32_t)width;
	entry->rectangle[3] = origin[1] + (int32_t)height;
	memcpy(entry->control, control, sizeof(entry->control));
	entry->launch = 1;
}

/* (a frame's pre-pass: the frame before's list kept whole, this one's begun) */
static void lt_work_turn(void)
{
	if (!lt_work_used)
		return;
	memcpy(lt_work_last, lt_work_now, lt_work_used * sizeof(lt_work_now[0]));
	lt_work_last_used = lt_work_used;
	lt_work_used = 0;
}

/* the image the pre-pass draws this frame's inputs into, given the one it
drew the last frame's into (inputs): the light pass kept that one as its
previous (the pass's end, xgpu_vulkan_lt_draw), so the stream takes the
image previous was, ours until now, and previous is ours from now (the
stream's own inputs where none was handed over). Called at the pre-pass's
BEGIN, after the last frame's inputs are read for the last time (the
decals' compose again) and before the checkpoint's service, which then
saves and puts back a previous that is ours */
struct xgpu_vulkan_image *xgpu_vulkan_lt_inputs_next(struct xgpu_vulkan_image *inputs)
{
	struct xgpu_vulkan_image *next;

	/* (lt2 keeps no frame before's inputs) */
	if (xgpu_vulkan_lt2_on())
		return inputs;
	if (!lt.spare || lt.previous != inputs)
		return inputs;
	next = lt.spare;
	lt.spare = NULL;
	return next;
}

/* (read between frames, the replay's frames played: the last one's own) */
const char *xgpu_vulkan_lt_work(void)
{
	size_t index, used = 0;

	lt_work_turn();
	lt_work_text[0] = 0;
	for (index = 0; index < lt_work_last_used && used < sizeof(lt_work_text) - 1; index++)
	{
		const struct lt_work_entry *entry = &lt_work_last[index];
		const char *name = entry->name ? entry->name : "?";
		int written;

		if (entry->launch)
			written = snprintf(lt_work_text + used, sizeof(lt_work_text) - used,
				"%s launch %d,%d,%d,%d c%x,%x,%x,%x\n", name, entry->rectangle[0], entry->rectangle[1],
				entry->rectangle[2], entry->rectangle[3], (unsigned)entry->control[0], (unsigned)entry->control[1],
				(unsigned)entry->control[2], (unsigned)entry->control[3]);
		else
			written = snprintf(lt_work_text + used, sizeof(lt_work_text) - used,
				"%s f%u/%u/%u%u%u %d,%d,%d,%d c%x,%x,%x,%x\n", name, entry->formats[0], entry->formats[1],
				entry->formats[2], entry->formats[3], entry->formats[4], entry->rectangle[0], entry->rectangle[1],
				entry->rectangle[2], entry->rectangle[3], (unsigned)entry->control[0], (unsigned)entry->control[1],
				(unsigned)entry->control[2], (unsigned)entry->control[3]);
		if (written <= 0)
			break;
		used += (size_t)written < sizeof(lt_work_text) - used ? (size_t)written : sizeof(lt_work_text) - 1 - used;
	}
	return lt_work_text;
}

static struct xgpu_vulkan_image *lt_image_free(struct xgpu_vulkan_image *image);
static void lt_object_lamps_restart(void);
static void lt_di_reset(void);
int xgpu_vulkan_lt_images(struct xgpu_vulkan_lt_image *out, int most)
{
	struct xgpu_vulkan_lt_image mine[] = { { "lt.means0", &lt.means[0] }, { "lt.means1", &lt.means[1] },
		{ "lt.previous", &lt.previous }, { "lt.guides", &lt.guides }, { "lt.table", &lt.table },
		{ "lt.reservoirs0", &lt.reservoirs[0] }, { "lt.reservoirs1", &lt.reservoirs[1] }, { "lt.final", &lt.final },
		{ "lt.forward_table", &lt.forward_table }, { "lt.emitter_visibility", &lt.emitter_visibility } };
	int count = 0, index;

	for (index = 0; index < (int)(sizeof(mine) / sizeof(mine[0])) && count < most; index++)
		out[count++] = mine[index];
	count += xgpu_vulkan_lt_indirect_images(out + count, most - count);
	count += xgpu_vulkan_denoise_images(out + count, most - count);
	count += xgpu_vulkan_stream_lt_images(out + count, most - count);
	return count;
}

/* HALO_LT_STATE_LOG=N (debug: two plays' state compared, the leaks a
checkpoint must not have): the first N frames after each start, every
image's digest logged before the pass and after it; HALO_LT_STATE_EVERY=M
(and HALO_LT_STATE_FROM=F): each M-th pre-pass frame's (from F) after it */
static float lt_state_frame;

static void lt_state_log(const char *when, struct xgpu_vulkan_image *inputs)
{
	static long frames = -1;
	struct xgpu_vulkan_lt_image images[XGPU_VULKAN_LT_IMAGES_MOST];
	char line[4096];
	size_t used;
	int count, index;

	if (frames < 0)
		frames = getenv("HALO_LT_STATE_LOG") ? atol(getenv("HALO_LT_STATE_LOG")) : 0;
	/* (HALO_LT_STATE_EVERY=M: and each M-th pre-pass frame's after) */
	if (getenv("HALO_LT_STATE_EVERY") && !strcmp(when, "after") && lt_state_frame >= 1.0f &&
		!((long)lt_state_frame % atol(getenv("HALO_LT_STATE_EVERY"))) &&
		(!getenv("HALO_LT_STATE_FROM") || (long)lt_state_frame >= atol(getenv("HALO_LT_STATE_FROM"))))
		;
	else if (!frames || (long)lt.since_start > frames)
		return;
	count = xgpu_vulkan_lt_images(images, XGPU_VULKAN_LT_IMAGES_MOST);
	used = (size_t)snprintf(line, sizeof(line), "lt state %lu %s (pre-pass frame %.0f): inputs=%016llx",
		lt.since_start, when, lt_state_frame,
		(unsigned long long)xgpu_vulkan_image_digest(inputs));
	for (index = 0; index < count && used < sizeof(line); index++)
		used += (size_t)snprintf(line + used, sizeof(line) - used, " %s=%016llx", images[index].name,
			(unsigned long long)xgpu_vulkan_image_digest(*images[index].image));
	host_logf(HOST_LOG_WARN, "vulkan: %s", line);
}


/* every piece of the pass's state that one frame leaves to the next, as at
the stream's start (a reload: a replay played from its start again draws
what the game drew, bit for bit): its images let go (made again, zero, as
at their first use), the light table's rows and ids and the frame before's,
the lamp's, the reservoirs' and the images' turns, the level's light
sources' set (taken again from the lists, its visibility traced again), the
live flag; and the images the occlusion's sets name, none. The settings,
kernels and pipelines are the reload's own (lt_shaders). The bounce and the
denoiser restart theirs by the kernels' generation. */
static void lt_restart(void)
{
	struct xgpu_vulkan_image **images[] = { &lt.means[0], &lt.means[1], &lt.previous, &lt.dump, &lt.table,
		&lt.reservoirs[0], &lt.reservoirs[1], &lt.final, &lt.forward_table, &lt.emitter_visibility, &lt.low_inputs,
		&lt.low_guides, &lt.full, &lt.di_grid_image, &lt.di_records };
	size_t index;

	xgpu_vulkan_rt_bounce_set(NULL);
	lt.bound = NULL;
	xgpu_vulkan_lt_table_set(NULL);
	/* (previous, where it is the stream's inputs still, left to the stream:
	ours the spare, let go; xgpu_vulkan_lt_inputs_next) */
	if (lt.spare)
	{
		lt.previous = NULL;
		lt.spare = lt_image_free(lt.spare);
	}
	for (index = 0; index < sizeof(images) / sizeof(images[0]); index++)
		*images[index] = lt_image_free(*images[index]);
	lt.previous_valid = 0;
	lt.reservoirs_valid = lt.emitter_reservoirs_valid = 0;
	lt.current = lt.ids_current = lt.reservoir_current = 0;
	lt.had_light = 0;
	memset(lt.last_lamp, 0, sizeof(lt.last_lamp));
	lt.since_start = 0;
	memset(&lt.reshade_params, 0, sizeof(lt.reshade_params));
	memset(lt.first_person, 0, sizeof(lt.first_person));
	lt.handled = 0;
	memset(lt.texels, 0, sizeof(lt.texels));
	memset(lt.previous_texels, 0, sizeof(lt.previous_texels));
	lt.previous_rows = 0;
	memset(lt.ids, 0, sizeof(lt.ids));
	memset(lt.rows, 0, sizeof(lt.rows));
	lt.ids_frame = 0;
	lt.live = 0;
	lt.emitter_version = lt.emitter_uploaded = lt.emitter_seen = lt.emitter_solved = 0;
	memset(lt.emitter_grid, 0, sizeof(lt.emitter_grid));
	memset(lt.emitter_counts, 0, sizeof(lt.emitter_counts));
	memset(lt.emitter_bases, 0, sizeof(lt.emitter_bases));
	lt_object_lamps_restart();
	lt_di_reset();
}

/* the unified direct light's kernels, the light store's (lt/di.glsl's
STORE_DIRECT) where HALO_LT_STORE=1, else the plain ones, as before it:
the passes' and the raygen kernels' (once they are made) */
static void lt_di_store_select(void)
{
	int store = lt.di_store && lt.di_stored[0] && lt.di_stored[1];
	VkShaderModule *kernels = store ? lt.di_stored : lt.di_plain;

	if (!lt.di_plain[0])
		return;
	lt.di_pass.pixel_shader = kernels[0];
	lt.di_guides.pixel_shader = kernels[0];
	lt.di_level_pass.pixel_shader = kernels[1];
	/* (the launched ones as the device has them: NULL where it runs none) */
	lt.di_level_launch = kernels[2];
	lt.di_shade = kernels[3];
}

static int lt_shaders(void)
{
	struct xgpu_vulkan_sampler_description sampler;
	int reloaded = __atomic_exchange_n(&lt_reload_asked, 0, __ATOMIC_ACQ_REL);

	if (reloaded)
	{
		lt.made = lt.failed = lt.prepared = lt.previous_valid = 0;
		/* (every history as at the stream's start, so that a replay played
		from its start again draws what the game drew: the reservoirs, the
		table's frame before, the images' turns) */
		lt_restart();
		lt_generation++;
	}
	if (lt.made)
		return 1;
	if (lt.failed)
		return 0;
	lt.vertex = lt_shader("e1.vert", lt_e1_vertex_spirv, sizeof(lt_e1_vertex_spirv) / sizeof(uint32_t));
	/* (its RADV set's on RADV: LT_RQ_KERNEL) */
	lt.fragment = lt_rq_proceed_first() ?
		lt_shader("e1.frag", lt_e1_spirv_radv, sizeof(lt_e1_spirv_radv) / sizeof(uint32_t)) :
		lt_shader("e1.frag", lt_e1_spirv, sizeof(lt_e1_spirv) / sizeof(uint32_t));
	memset(&sampler, 0, sizeof(sampler));
	sampler.minify = sampler.magnify = XGPU_VULKAN_FILTER_POINT;
	sampler.mip = XGPU_VULKAN_MIP_NONE;
	sampler.address[0] = sampler.address[1] = sampler.address[2] = XGPU_VULKAN_ADDRESS_CLAMP;
	sampler.anisotropy = 1;
	lt.sampler = xgpu_vulkan_sampler(&sampler);
	if (!lt.vertex || !lt.fragment || !lt.sampler)
	{
		host_logf(HOST_LOG_WARN, "vulkan: light transport E1: its pass cannot be made");
		lt.failed = 1;
		return 0;
	}
	memset(&lt.pass, 0, sizeof(lt.pass));
	lt.pass.vertex_shader = lt.vertex;
	lt.pass.pixel_shader = lt.fragment;
	lt.pass.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	lt.pass.color_mask = 15;
	lt.pass.color_format = XGPU_VULKAN_FORMAT_RGBA32F;
	lt.pass.samples = 1;
	lt.copy = lt.pass;
	lt.copy.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
	/* (the unified direct light's kernel, the default; HALO_LT_DI=old off) */
	lt.di_fragment = xgpu_vulkan_lt_kernel("e1_di.frag");
	lt.di_pass = lt.pass;
	lt.di_pass.pixel_shader = lt.di_fragment;
	/* (its reservoirs' draws, LT_RESERVOIR: a kernel of their own, so neither
	takes the other's registers) */
	lt.di_reservoir_fragment = xgpu_vulkan_lt_kernel("e1_di_reservoir.frag");
	lt.di_reservoir_pass = lt.pass;
	lt.di_reservoir_pass.pixel_shader = lt.di_reservoir_fragment;
	/* (the level's light sources' reservoirs (the left part) a kernel of
	their own, without the dynamic lights' arrays; the main draw's RIS too,
	which it draws only without reservoirs: lt/di.glsl's main) */
	lt.di_level_fragment = xgpu_vulkan_lt_kernel("e1_di_reservoir_level.frag");
	lt.di_level_pass = lt.pass;
	lt.di_level_pass.pixel_shader = lt.di_level_fragment;
	lt.di_ris_fragment = xgpu_vulkan_lt_kernel("e1_di_ris.frag");
	lt.di_ris_pass = lt.pass;
	lt.di_ris_pass.pixel_shader = lt.di_ris_fragment;
	/* (the main draw's raygen kernels, where the device runs them:
	lt_di_wave) */
	{
		struct xgpu_vulkan_capabilities capabilities;

		xgpu_vulkan_capabilities(&capabilities);
		lt.di_shade = capabilities.ray_reorder ? xgpu_vulkan_lt_kernel("e1_di_shade.rgen") : VK_NULL_HANDLE;
		lt.di_trace = capabilities.ray_reorder ? xgpu_vulkan_lt_kernel("e1_di_trace.rgen") : VK_NULL_HANDLE;
		lt.di_level_launch = capabilities.ray_reorder ? xgpu_vulkan_lt_kernel("e1_di_reservoir_level.rgen") :
			VK_NULL_HANDLE;
		lt.di_reservoir_launch = capabilities.ray_reorder ? xgpu_vulkan_lt_kernel("e1_di_reservoir.rgen") :
			VK_NULL_HANDLE;
		/* (the light store's (HALO_LT_STORE=1): lt_di_store_select) */
		lt.di_plain[0] = lt.di_fragment;
		lt.di_plain[1] = lt.di_level_fragment;
		lt.di_plain[2] = lt.di_level_launch;
		lt.di_plain[3] = lt.di_shade;
		lt.di_stored[0] = xgpu_vulkan_lt_kernel("e1_di_store.frag");
		lt.di_stored[1] = xgpu_vulkan_lt_kernel("e1_di_reservoir_level_store.frag");
		lt.di_stored[2] = capabilities.ray_reorder ? xgpu_vulkan_lt_kernel("e1_di_reservoir_level_store.rgen") :
			VK_NULL_HANDLE;
		lt.di_stored[3] = capabilities.ray_reorder ? xgpu_vulkan_lt_kernel("e1_di_shade_store.rgen") :
			VK_NULL_HANDLE;
	}
	lt.di_prepared = 0;
	/* (the main draws with the guide's extra output: the direct diffuse
	light, xgpu_vulkan_lt.h's format) */
	lt.pass_guides = lt.pass;
	lt.pass_guides.motion_format = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.pass_guides.motion_mask = 15;
	/* (the materials' three: LT_MAIN_GUIDES') */
	lt.pass_guides.extra_formats[0] = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.pass_guides.extra_formats[1] = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.pass_guides.extra_formats[2] = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.di_guides = lt.pass_guides;
	lt.di_guides.pixel_shader = lt.di_fragment;
	lt.di_ris_guides = lt.pass_guides;
	lt.di_ris_guides.pixel_shader = lt.di_ris_fragment;
	lt_di_store_select();
	/* (the lighting at a reduced resolution, lt_scaled: the inputs and
	guides shrunk, two outputs; the light upsampled) */
	memset(&lt.scale_down, 0, sizeof(lt.scale_down));
	lt.scale_down.vertex_shader = lt.vertex;
	lt.scale_down.pixel_shader = xgpu_vulkan_lt_kernel("scale_down.frag");
	lt.scale_down.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	lt.scale_down.color_mask = 15;
	lt.scale_down.color_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	lt.scale_down.motion_format = XGPU_VULKAN_FORMAT_RGBA32_UINT;
	lt.scale_down.motion_mask = 15;
	lt.scale_down.samples = 1;
	/* (the material pass's targets at them: three RGBA16F) */
	memset(&lt.scale_down_material, 0, sizeof(lt.scale_down_material));
	lt.scale_down_material.vertex_shader = lt.vertex;
	lt.scale_down_material.pixel_shader = xgpu_vulkan_lt_kernel("scale_down_material.frag");
	lt.scale_down_material.primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	lt.scale_down_material.color_mask = 15;
	lt.scale_down_material.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.scale_down_material.motion_format = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.scale_down_material.motion_mask = 15;
	lt.scale_down_material.extra_formats[0] = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.scale_down_material.samples = 1;
	lt.scale_up = lt.pass;
	lt.scale_up.pixel_shader = xgpu_vulkan_lt_kernel("scale_up.frag");
	/* (half floats: the output's light is written and read once a frame, its
	bandwidth the upsample's cost at 4K; the light's range and the shares
	in alpha fit them) */
	lt.scale_up.color_format = XGPU_VULKAN_FORMAT_RGBA16F;
	lt.made = 1;
	/* (a reload's pipeline made now, so the next play draws with it) */
	if (reloaded)
		(void)xgpu_vulkan_pipeline(&lt.pass);
	return 1;
}

/* an image of the pass's let go (never one the sets still name): NULL */
static struct xgpu_vulkan_image *lt_image_free(struct xgpu_vulkan_image *image)
{
	if (xgpu_vulkan_rt_bounce_bound(image))
		xgpu_vulkan_rt_bounce_set(NULL);
	xgpu_vulkan_image_destroy(image);
	return NULL;
}

/* (lt_image's, with usage's bits too: an image made again where it has not
them) */
static struct xgpu_vulkan_image *lt_image_with(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height, uint8_t usage)
{
	struct xgpu_vulkan_image_description description;

	if (image && xgpu_vulkan_image_description(image)->width == width &&
		xgpu_vulkan_image_description(image)->height == height &&
		(xgpu_vulkan_image_description(image)->usage & usage) == usage)
		return image;
	/* (never one the sets still name) */
	if (xgpu_vulkan_rt_bounce_bound(image))
		xgpu_vulkan_rt_bounce_set(NULL);
	xgpu_vulkan_image_destroy(image);
	memset(&description, 0, sizeof(description));
	description.type = XGPU_VULKAN_IMAGE_2D;
	description.format = format;
	description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET | usage;
	description.width = width;
	description.height = height;
	description.depth_or_layers = 1;
	description.levels = 1;
	return xgpu_vulkan_image_create(&description);
}

static struct xgpu_vulkan_image *lt_image(struct xgpu_vulkan_image *image, uint8_t format, uint32_t width,
	uint32_t height)
{
	return lt_image_with(image, format, width, height, 0);
}

/* the reservoirs' usage: storage too where their raygen kernels may write
them (lt_reservoir_draw) */
static uint8_t lt_reservoir_usage(void)
{
	return lt.di_level_launch && lt.di_reservoir_launch ? XGPU_VULKAN_USAGE_STORAGE : 0;
}

/* the main draw's targets' usage: storage too where its raygen kernels may
write them (lt_di_wave) */
static uint8_t lt_wave_usage(void)
{
	return lt.di_shade && lt.di_trace ? XGPU_VULKAN_USAGE_STORAGE : 0;
}

/* a cells' texel of the clusters' slice (xgpu.h) */
static const uint32_t *lt_texel(const unsigned char *cells, int index)
{
	return (const uint32_t *)(const void *)(cells + ((XGPU_DYNAMIC_LIGHTS_GRID_X * XGPU_DYNAMIC_LIGHTS_GRID_Y *
		XGPU_DYNAMIC_LIGHTS_GRID_Z) + index) * 16);
}

/* the view's shadowed flashlight into the parameters: 0 where there is none */
static int lt_light(const unsigned char *cells, const struct xgpu_dynamic_lights_block *block, struct lt_params *params)
{
	const uint32_t *head = lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 1);
	const uint32_t *slots = lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT);
	int slot, light, count = (int)block->grid[0][3], index;

	if (!head[0] || head[0] > XGPU_DYNAMIC_LIGHTS_FLASHLIGHTS)
		return 0;
	slot = (int)head[0] - 1;
	light = (int)slots[slot] - 1;
	if (light < 0 || light >= count || light >= XGPU_DYNAMIC_LIGHTS_MAXIMUM)
		return 0;
	memcpy(params->light, block->position[light], sizeof(params->light));
	memcpy(params->color, block->color[light], sizeof(params->color));
	memcpy(&params->color[3], &head[1], sizeof(float));
	memcpy(params->forward, lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 2 + 3 * slot), sizeof(float) * 3);
	memcpy(params->up, lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 3 + 3 * slot), sizeof(float) * 3);
	memcpy(params->left, lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 4 + 3 * slot), sizeof(float) * 3);
	/* (forward.w, its emitter's radius: the list's record's, lt_table) */
	params->forward[3] = 0.0f;
	memcpy(params->lamp, lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 23), sizeof(float) * 3);
	/* (lamp.w, its power over its colour taken to linear: the list's record's,
	lt_table) */
	params->lamp[3] = 0.0f;
	params->owners[0] = lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 14)[3];
	for (index = 0; index < XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_FALLOFF / 4; index++)
		memcpy(&params->falloff[index * 4], lt_texel(cells, XGPU_DYNAMIC_LIGHTS_ATTENUATION + index), 16);
	return params->light[3] != 0.0f;
}

/* ---------- W2: every light (~/dev/rt2-realtime-design.md, sections 1.2
and 5's W2). The C4 light list (xgpu_vulkan_lt_lights.h, the window's that
came last) gives each of the block's lights (matched by where it is drawn)
its kind, emitter, emitter radius, frame, cone, gel, owner, linear power and
stable id; a light the list does not have (a recording from before the list,
the bounce's) is taken from the block alone: a point or a spot at its
position, its radius lt_lights.c's rule, its power the block's colour, no
owner. Its row in the light table is its index in the block, so the cells'
masks name it; the view's shadowed flashlight keeps E1's own path (its row
skipped). The suns are the list's directional lights. */

/* HALO_LT_MASK ("emitters,objects", checking: the workbench's light by term,
tools/rt2_bench.py terms): the level's light sources (the solved lamps) and
the objects' own lamps left out of the pass and its bounce, by their counts
in the pass's uniforms; the table's lights are HALO_LT_KIND_OFF's, the
flashlight HALO_LT_DROP's */
enum
{
	LT_MASK_EMITTERS = 1,
	LT_MASK_OBJECTS = 2,
};

/* HALO_LT_KIND_OFF's kinds (checking, the workbench's terms: the kinds named,
by commas, left out of the pass; a sun's "sun", a wide sky light's "fill", a
level lit live's outdoor ambient dome "dome"). It isolates a kind's light;
it scales nothing: every light's power is its record's */
#define LT_KINDS_SCALED 6
#define LT_KIND_SCALE_DOME 5
static const char *const lt_kind_names[LT_KINDS_SCALED] = { "point", "spot", "panel", "sun", "fill", "dome" };

static void lt_settings(void)
{
	const char *given;
	int kind;

	if (lt.settings_read == (int)xgpu_vulkan_lt_settings_generation())
		return;
	lt.settings_read = (int)xgpu_vulkan_lt_settings_generation();
	lt.only_ids = 0;
	/* (the denoisers' guides: HALO_LT_GUIDES=1, or a guide shown,
	HALO_LT_GUIDE_VIEW=<name>[.a]: .a its alpha, the indirect ones' hit
	distance) */
	lt.guide_view = -1;
	given = getenv("HALO_LT_GUIDE_VIEW");
	if (given && *given)
	{
		size_t length = strcspn(given, ".");
		int alpha = given[length] == '.';

		for (kind = 0; kind < XGPU_VULKAN_LT_GUIDES; kind++)
			if (strlen(xgpu_vulkan_lt_guide_names[kind]) == length &&
				!strncmp(given, xgpu_vulkan_lt_guide_names[kind], length))
				lt.guide_view = kind;
		/* (HALO_LT_MATERIAL_CHECK's images: past the guides) */
		if (!strncmp(given, "material_fused", length) && length == 14)
			lt.guide_view = XGPU_VULKAN_LT_GUIDES;
		if (!strncmp(given, "material_classic", length) && length == 16)
			lt.guide_view = XGPU_VULKAN_LT_GUIDES + 1;
		if (!strncmp(given, "material_class", length) && length == 14)
			lt.guide_view = XGPU_VULKAN_LT_GUIDES + 2;
		lt.guide_show = alpha ? LT_SHOW_DISTANCE : LT_SHOW_LIGHT;
		if (lt.guide_view >= XGPU_VULKAN_LT_GUIDES)
			lt.guide_show = alpha ? LT_SHOW_ALPHA_GREY : LT_SHOW_ALPHA_ONE;
		if (lt.guide_view == XGPU_VULKAN_LT_GUIDE_INDIRECT_DIFFUSE)
			lt.guide_show |= LT_SHOW_HALF;
		host_logf(HOST_LOG_WARN, "vulkan: light transport: %s guide view "
			"\"%s\" (checking)", lt.guide_view >= 0 ? "the" : "no such", given);
	}
	given = getenv("HALO_LT_GUIDES");
	/* (and always for DLSS Ray Reconstruction, which reads them) */
	lt.guides_on = (given && strcmp(given, "0")) || lt.guide_view >= 0 || xgpu_vulkan_dlss_lt_selected();
	/* (HALO_LT_MATERIAL_RAYS=1, checking: the guides' materials the main
	draw's primary rays', not the material pass's: xgpu_vulkan_lt_guides_get) */
	given = getenv("HALO_LT_MATERIAL_RAYS");
	lt.material_rays = given && atoi(given) == 1;
	given = getenv("HALO_LT_ONLY");
	lt.only = given && !strcmp(given, "flashlight") ? 1 : given && !strcmp(given, "others") ? 2 : 0;
	/* (ids:<hex>,<hex>: those lights alone, by their id's low word, the
	flashlight's E1 path left out; the truth's per-light parts) */
	if (given && !strncmp(given, "ids:", 4))
	{
		const char *at = given + 4;

		lt.only = 3;
		while (*at && lt.only_ids < LT_ONLY_IDS)
		{
			char *end;

			lt.only_id[lt.only_ids++] = (uint32_t)strtoul(at, &end, 16);
			at = *end == ',' ? end + 1 : end;
			if (end == at && *at != ',')
				break;
		}
	}
	given = getenv("HALO_LT_STORE");
	lt.di_store = given && atoi(given) > 0;
	lt_di_store_select();
	lt.heroes_on = !getenv("HALO_LT_HEROES") || strcmp(getenv("HALO_LT_HEROES"), "0");
	lt.restir_on = !getenv("HALO_LT_RESTIR") || strcmp(getenv("HALO_LT_RESTIR"), "0");
	lt.sun_on = !getenv("HALO_LT_SUN") || strcmp(getenv("HALO_LT_SUN"), "0");
	lt.sky_light = !getenv("HALO_LT_SKY_LIGHT") || strcmp(getenv("HALO_LT_SKY_LIGHT"), "0");
	/* (HALO_LT_REUSE=0: RIS alone each frame, no reservoirs kept: unbiased,
	the reuse's check) */
	lt.reuse_on = !getenv("HALO_LT_REUSE") || strcmp(getenv("HALO_LT_REUSE"), "0");
	/* (the unified direct light, lt/di.glsl, in place of the flashlight's
	path, the heroes, the punctual and the light sources' ReSTIR and the
	object lamps' RIS: the pass's own; HALO_LT_DI=old, comparing: those) */
	given = getenv("HALO_LT_DI");
	{
		int on = !(given && !strcmp(given, "old"));

		if (on != lt.di_on)
			host_logf(on ? HOST_LOG_INFO : HOST_LOG_WARN, "vulkan: light transport: the unified direct light %s",
				on ? "on" : "off (HALO_LT_DI=old, comparing)");
		lt.di_on = on;
	}
	given = getenv("HALO_LT_KIND_OFF");
	for (kind = 0; kind < LT_KINDS_SCALED; kind++)
	{
		const char *at = given ? strstr(given, lt_kind_names[kind]) : NULL;
		size_t length = strlen(lt_kind_names[kind]);

		lt.kind_off[kind] = at && (at == given || at[-1] == ',') && (at[length] == ',' || !at[length]);
	}
	given = getenv("HALO_LT_MASK");
	lt.mask = (given && strstr(given, "emitters") ? LT_MASK_EMITTERS : 0) |
		(given && strstr(given, "objects") ? LT_MASK_OBJECTS : 0);
	if (lt.mask)
		host_logf(HOST_LOG_WARN, "vulkan: light transport: mask %d (checking)", lt.mask);
	/* (checking: HALO_LT_TABLE_LOG=1 each frame's lights as the pass has
	them, HALO_LT_E1_UNSHADOWED=1 no shadow rays) */
	lt.table_log = getenv("HALO_LT_TABLE_LOG") && strcmp(getenv("HALO_LT_TABLE_LOG"), "0");
	lt.unshadowed = getenv("HALO_LT_E1_UNSHADOWED") && strcmp(getenv("HALO_LT_E1_UNSHADOWED"), "0");
	given = getenv("HALO_LT_DROP");
	lt.drop_kind = !given || !*given ? -2 : !strcmp(given, "all") ? 9 : !strcmp(given, "flashlight") ? 8 : -2;
	/* (id:<hex>: that light alone, by its id's low word) */
	if (given && !strncmp(given, "id:", 3))
	{
		lt.drop_kind = 10;
		lt.drop_id = (uint32_t)strtoul(given + 3, NULL, 16);
	}
	for (kind = 0; kind < 3; kind++)
		if (given && !strcmp(given, lt_kind_names[kind]))
			lt.drop_kind = kind;
	if (!lt.sky_light)
		host_logf(HOST_LOG_WARN, "vulkan: light transport: the sky tag's dome and fills the sky light, not the drawn "
			"sky (HALO_LT_SKY_LIGHT=0, comparing)");
	if (lt.only || !lt.heroes_on || !lt.restir_on || !lt.sun_on || getenv("HALO_LT_KIND_OFF") || lt.drop_kind != -2)
		host_logf(HOST_LOG_WARN, "vulkan: light transport: only %d, heroes %d, ReSTIR %d, sun %d, kinds off %d %d %d "
			"%d %d %d, drop %d (checking)", lt.only, lt.heroes_on, lt.restir_on, lt.sun_on, lt.kind_off[0],
			lt.kind_off[1], lt.kind_off[2], lt.kind_off[3], lt.kind_off[4], lt.kind_off[5], lt.drop_kind);
}

/* (HALO_LT_TABLE_LOG: each row's record's flags this frame, its object's
absence in the top bit; 0 a row from the block alone; and its record's
object (0xffffffff none) and owner) */
static uint32_t lt_row_flags[XGPU_DYNAMIC_LIGHTS_MAXIMUM], lt_row_object[XGPU_DYNAMIC_LIGHTS_MAXIMUM],
	lt_row_owner[XGPU_DYNAMIC_LIGHTS_MAXIMUM];

/* a record's gel (its gel_slot past XGPU_LT_GEL_TEXTURE: the scene's
texture slot of its cube map) among the gels the pass projects: its entry
plus 1 for the table's texel 6's z, 0 none; -1 where its cube map is not
found yet (the light waits a frame for it, dark, never lit without its gel);
an entry kept for its slot while named this frame or the last */
static int lt_gel(const struct xgpu_stream_lt_light *light)
{
	uint32_t texture, entry, free = XGPU_VULKAN_RT_GELS;

	if (light->gel_slot < XGPU_LT_GEL_TEXTURE)
		return 0;
	texture = (uint32_t)(light->gel_slot - XGPU_LT_GEL_TEXTURE);
	if (!xgpu_vulkan_rt_gel_found(texture))
		return -1;
	for (entry = 0; entry < XGPU_VULKAN_RT_GELS; entry++)
	{
		if (lt.gels[entry] == texture)
		{
			lt.gel_named[entry] = lt.gel_frame;
			return (int)entry + 1;
		}
		if (free == XGPU_VULKAN_RT_GELS && (!lt.gels[entry] || lt.gel_named[entry] + 1 < lt.gel_frame))
			free = entry;
	}
	if (free == XGPU_VULKAN_RT_GELS)
	{
		if (!lt.gels_full_said)
			host_logf(HOST_LOG_WARN, "vulkan: light transport: more than %u gels in a frame: a light waits for "
				"room", XGPU_VULKAN_RT_GELS);
		lt.gels_full_said = 1;
		return -1;
	}
	lt.gels[free] = texture;
	lt.gel_named[free] = lt.gel_frame;
	return (int)free + 1;
}

/* the list's record of the block's light at position (its 1 / radius in
w): the same place (within a millimetre) and reach; NULL none */
static const struct xgpu_stream_lt_light *lt_record(const struct xgpu_stream_lt_light *list, int count,
	const float position[4])
{
	int index;

	for (index = 0; index < count; index++)
	{
		const struct xgpu_stream_lt_light *light = &list[index];
		float dx = light->position[0] - position[0], dy = light->position[1] - position[1];
		float dz = light->position[2] - position[2], reach = position[3] != 0.0f ? 1.0f / fabsf(position[3]) : 0.0f;

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL && dx * dx + dy * dy + dz * dz < 1.0e-6f &&
			fabsf(light->range - reach) <= 1.0e-3f * (reach > 1.0f ? reach : 1.0f))
			return light;
	}
	return NULL;
}

/* a record's power as the pass uses it: the record's own, its flux from the
game's light worked out once by the list (lt_lights_build.c); none where
HALO_LT_KIND_OFF leaves its kind out (checking) */
static void lt_power(const struct xgpu_stream_lt_light *light, int kind, float power[3])
{
	int channel;

	for (channel = 0; channel < 3; channel++)
		power[channel] = lt.kind_off[kind] ? 0.0f : light->power[channel];
}

static void lt_set(float texel[4], float x, float y, float z, float w)
{
	texel[0] = x;
	texel[1] = y;
	texel[2] = z;
	texel[3] = w;
}

/* the block's light index's kind (LT_KIND_*, LT_KIND_SKIP) as the list or
the block has it, for HALO_LT_DROP */
static int lt_block_kind(const struct xgpu_dynamic_lights_block *block, int index,
	const struct xgpu_stream_lt_light *list, int count)
{
	const struct xgpu_stream_lt_light *light = lt_record(list, count, block->position[index]);

	if (light)
		return light->flags & XGPU_LT_LIGHT_FLASHLIGHT ? 8 : light->kind == XGPU_LT_LIGHT_SPOT ? LT_KIND_SPOT :
			light->kind == XGPU_LT_LIGHT_PANEL ? LT_KIND_PANEL : LT_KIND_POINT;
	return block->cone[index][3] > 0.0f ? LT_KIND_SPOT : LT_KIND_POINT;
}

void xgpu_vulkan_lt_block_filter(struct xgpu_dynamic_lights_block *block, uint32_t count)
{
	const struct xgpu_stream_lt_light *list;
	int listed, index;

	/* (in any mode: the classic's "off" too) */
	if (!getenv("HALO_LT_DROP"))
		return;
	lt_settings();
	if (lt.drop_kind == -2)
		return;
	list = xgpu_vulkan_lt_lights(xgpu_vulkan_lt_lights_window(), &listed, NULL);
	for (index = 0; index < (int)count && index < XGPU_DYNAMIC_LIGHTS_MAXIMUM; index++)
	{
		int kind = lt_block_kind(block, index, list, listed);
		const struct xgpu_stream_lt_light *light = lt.drop_kind == 10 ? lt_record(list, listed, block->position[index]) :
			NULL;

		if (lt.drop_kind == 9 || kind == lt.drop_kind || (light && light->id[0] == lt.drop_id))
			block->color[index][0] = block->color[index][1] = block->color[index][2] = 0.0f;
	}
}

/* ---------- the level's light sources (xgpu_vulkan_lt_lights.h's set)

Built once a set, into the table's rows from LT_EMITTER_ROW (above). Each
group's triangles are sampled by area, a group by its power: anywhere by its
share of the level's, and within the grid by its light at the cell's middle
(power over the distance squared, none where its plane faces away from the
whole cell), the cell's LT_EMITTER_CELL_GROUPS strongest. */

struct lt_emitter_group
{
	int first, count;
	float area, power, low[3], high[3], middle[3], axis[3];
	/* (every triangle facing within ~18 degrees of axis) */
	int flat;
};

static float lt_emitter_texels[LT_EMITTER_TEXELS][4];
/* each cell's groups (-1 none) and their light there unshadowed, the
strongest first, before the visibility (lt_emitter_visibility) scales them */
#define LT_EMITTER_CELLS_MAXIMUM (LT_EMITTER_TEXELS / LT_EMITTER_CELL_TEXELS)
static int lt_emitter_cell_groups[LT_EMITTER_CELLS_MAXIMUM][LT_EMITTER_CELL_GROUPS];
static float lt_emitter_cell_weights[LT_EMITTER_CELLS_MAXIMUM][LT_EMITTER_CELL_GROUPS];
/* each group's middle, axis (its summed normal, unit), area, radiance and
whether it is flat (lt_lamp_rows' panels) */
#define LT_EMITTER_GROUPS_MAXIMUM 1024
static struct
{
	float middle[3], axis[3], area, radiance[3];
	int flat;
} lt_emitter_group_info[LT_EMITTER_GROUPS_MAXIMUM];
/* each cell's groups' weights as its chances have them (after the
visibility) */
static float lt_emitter_cell_final[LT_EMITTER_CELLS_MAXIMUM][LT_EMITTER_CELL_GROUPS];
/* the share of its weight a group keeps where no ray from the cell reached
it: none of the light is ever unreachable (the sampling stays unbiased
anyway: lt/e1.frag mixes in the level's power) */
#define LT_EMITTER_VISIBILITY_FLOOR 0.02f

/* a cell's texels: its groups each with its chance up to and with it, the
weights scaled by each group's share of rays that reached it from the cell
(visibility, NULL: all) */
static void lt_emitter_cell_write(int cell, float (*texels)[4], const float *visibility)
{
	float weights[LT_EMITTER_CELL_GROUPS], sum = 0.0f, up_to = 0.0f;
	int slot, last = -1;

	for (slot = 0; slot < LT_EMITTER_CELL_GROUPS; slot++)
	{
		float seen = visibility ? visibility[slot] : 1.0f;

		weights[slot] = lt_emitter_cell_groups[cell][slot] >= 0 ? lt_emitter_cell_weights[cell][slot] *
			(seen > LT_EMITTER_VISIBILITY_FLOOR ? seen : LT_EMITTER_VISIBILITY_FLOOR) : 0.0f;
		lt_emitter_cell_final[cell][slot] = weights[slot];
		sum += weights[slot];
		if (weights[slot] > 0.0f)
			last = slot;
	}
	for (slot = 0; slot < LT_EMITTER_CELL_GROUPS; slot++)
	{
		float *texel = texels[slot >> 1] + 2 * (slot & 1);
		int kept = slot <= last && lt_emitter_cell_groups[cell][slot] >= 0;

		up_to += kept ? weights[slot] : 0.0f;
		texel[0] = kept ? (float)lt_emitter_cell_groups[cell][slot] : -1.0f;
		texel[1] = kept && sum > 0.0f ? (slot == last ? 1.0f : up_to / sum) : 2.0f;
	}
}

static void lt_emitter_cross(const float a[3], const float b[3], float out[3])
{
	out[0] = a[1] * b[2] - a[2] * b[1];
	out[1] = a[2] * b[0] - a[0] * b[2];
	out[2] = a[0] * b[1] - a[1] * b[0];
}

/* a group's light at a cell (its middle, half its diagonal): 0 where the
group's plane faces away from all the cell */
static float lt_emitter_weight(const struct lt_emitter_group *group, const float middle[3], float half)
{
	float d2 = 0.0f, facing = 0.0f;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float below = group->low[axis] - middle[axis], above = middle[axis] - group->high[axis];
		float out = below > 0.0f ? below : above > 0.0f ? above : 0.0f;

		d2 += out * out;
		facing += (middle[axis] - group->middle[axis]) * group->axis[axis];
	}
	if (group->flat && facing < -half - 0.05f)
		return 0.0f;
	return group->power / (d2 > half * half ? d2 : half * half);
}

static void lt_emitter_tables(void)
{
	const struct xgpu_vulkan_lt_emitter *set;
	struct lt_emitter_group *groups;
	int count, group_count, solved, version, triangle, index, cell, cells, dims[3], axis;
	int triangle_base, cell_base;
	float total = 0.0f, running = 0.0f, low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
	float size;

	set = xgpu_vulkan_lt_emitters(&count, &group_count, &solved, &version);
	if (version == lt.emitter_version)
		return;
	lt.emitter_version = version;
	memset(lt.emitter_counts, 0, sizeof(lt.emitter_counts));
	lt.emitter_solved = 0;
	triangle_base = 2 * group_count;
	cell_base = (triangle_base + 3 * count + LT_TABLE_TEXELS - 1) / LT_TABLE_TEXELS * LT_TABLE_TEXELS;
	if (!set || count <= 0 || group_count <= 0 || group_count > LT_EMITTER_GROUPS_MAXIMUM ||
		cell_base + LT_TABLE_TEXELS > LT_EMITTER_TEXELS)
	{
		if (set)
			host_logf(HOST_LOG_WARN, "vulkan: light transport: the level's light sources (%d triangles) do not fit",
				count);
		return;
	}
	groups = calloc((size_t)group_count, sizeof(*groups));
	if (!groups)
		return;
	memset(lt_emitter_texels, 0, sizeof(lt_emitter_texels));
	for (index = 0; index < group_count; index++)
	{
		groups[index].first = -1;
		for (axis = 0; axis < 3; axis++)
		{
			groups[index].low[axis] = 1.0e30f;
			groups[index].high[axis] = -1.0e30f;
		}
		groups[index].flat = 1;
	}
	/* (the triangles in their groups' order: the game sends them so) */
	for (triangle = 0; triangle < count; triangle++)
	{
		const struct xgpu_vulkan_lt_emitter *in = &set[triangle];
		struct lt_emitter_group *group = &groups[in->group];
		float e1[3], e2[3], normal[3], area;
		int corner;

		if (group->first < 0)
			group->first = triangle;
		group->count = triangle - group->first + 1;
		for (axis = 0; axis < 3; axis++)
		{
			e1[axis] = in->corners[3 + axis] - in->corners[axis];
			e2[axis] = in->corners[6 + axis] - in->corners[axis];
		}
		lt_emitter_cross(e1, e2, normal);
		area = 0.5f * sqrtf(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
		group->area += area;
		for (axis = 0; axis < 3; axis++)
		{
			group->axis[axis] += normal[axis];
			for (corner = 0; corner < 3; corner++)
			{
				float v = in->corners[3 * corner + axis];

				group->low[axis] = v < group->low[axis] ? v : group->low[axis];
				group->high[axis] = v > group->high[axis] ? v : group->high[axis];
			}
		}
		lt_set(lt_emitter_texels[triangle_base + 3 * triangle], in->corners[0], in->corners[1], in->corners[2],
			group->area);
		lt_set(lt_emitter_texels[triangle_base + 3 * triangle + 1], e1[0], e1[1], e1[2], (float)in->group);
		lt_set(lt_emitter_texels[triangle_base + 3 * triangle + 2], e2[0], e2[1], e2[2], 0.0f);
	}
	for (index = 0; index < group_count; index++)
	{
		struct lt_emitter_group *group = &groups[index];
		const float *radiance = group->first >= 0 ? set[group->first].radiance : NULL;
		float length = sqrtf(group->axis[0] * group->axis[0] + group->axis[1] * group->axis[1] +
			group->axis[2] * group->axis[2]);

		if (!radiance || group->area <= 0.0f)
			continue;
		group->power = (0.2126f * radiance[0] + 0.7152f * radiance[1] + 0.0722f * radiance[2]) * group->area;
		for (axis = 0; axis < 3; axis++)
		{
			group->middle[axis] = 0.5f * (group->low[axis] + group->high[axis]);
			group->axis[axis] = length > 0.0f ? group->axis[axis] / length : 0.0f;
			low[axis] = group->low[axis] < low[axis] ? group->low[axis] : low[axis];
			high[axis] = group->high[axis] > high[axis] ? group->high[axis] : high[axis];
		}
		/* (flat: the summed normal nearly as long as the triangles' areas'
		sum, twice the area) */
		group->flat = length >= 0.95f * 2.0f * group->area;
		total += group->power;
	}
	if (!(total > 0.0f))
	{
		free(groups);
		return;
	}
	for (index = 0; index < group_count; index++)
	{
		const struct lt_emitter_group *group = &groups[index];
		const float *radiance = group->first >= 0 ? set[group->first].radiance : NULL;

		running += group->power;
		memcpy(lt_emitter_group_info[index].middle, group->middle, sizeof(group->middle));
		memcpy(lt_emitter_group_info[index].axis, group->axis, sizeof(group->axis));
		lt_emitter_group_info[index].area = group->area;
		lt_emitter_group_info[index].flat = group->flat && group->power > 0.0f;
		if (radiance)
			memcpy(lt_emitter_group_info[index].radiance, radiance, sizeof(lt_emitter_group_info[index].radiance));
		lt_set(lt_emitter_texels[2 * index], (float)(group->first < 0 ? 0 : group->first), (float)group->count,
			group->area, index == group_count - 1 ? 1.0f : running / total);
		if (radiance && group->power > 0.0f)
			lt_set(lt_emitter_texels[2 * index + 1], radiance[0], radiance[1], radiance[2], group->power / total);
	}
	/* (the grid: cells as small as its rows let them be) */
	cells = (LT_EMITTER_TEXELS - cell_base) / LT_EMITTER_CELL_TEXELS;
	for (axis = 0; axis < 3; axis++)
	{
		low[axis] -= LT_EMITTER_MARGIN;
		high[axis] += LT_EMITTER_MARGIN;
	}
	for (size = LT_EMITTER_CELL_LEAST;; size *= 1.125f)
	{
		long all = 1;

		for (axis = 0; axis < 3; axis++)
		{
			dims[axis] = (int)ceilf((high[axis] - low[axis]) / size);
			dims[axis] = dims[axis] < 1 ? 1 : dims[axis];
			all *= dims[axis];
		}
		if (all <= cells)
		{
			cells = (int)all;
			break;
		}
	}
	for (cell = 0; cell < cells; cell++)
	{
		float middle[3], weights[LT_EMITTER_CELL_GROUPS];
		int chosen[LT_EMITTER_CELL_GROUPS], kept = 0, at = cell, slot;
		float (*texels)[4] = &lt_emitter_texels[cell_base + cell * LT_EMITTER_CELL_TEXELS];

		for (axis = 0; axis < 3; axis++)
		{
			middle[axis] = low[axis] + ((float)(at % dims[axis]) + 0.5f) * size;
			at /= dims[axis];
		}
		for (index = 0; index < group_count; index++)
		{
			float w = groups[index].power > 0.0f ? lt_emitter_weight(&groups[index], middle, 0.5f * size * 1.7320508f) :
				0.0f;

			if (!(w > 0.0f))
				continue;
			/* (kept strongest first) */
			if (kept == LT_EMITTER_CELL_GROUPS && w <= weights[kept - 1])
				continue;
			slot = kept < LT_EMITTER_CELL_GROUPS ? kept++ : kept - 1;
			while (slot > 0 && weights[slot - 1] < w)
			{
				weights[slot] = weights[slot - 1];
				chosen[slot] = chosen[slot - 1];
				slot--;
			}
			weights[slot] = w;
			chosen[slot] = index;
		}
		for (slot = 0; slot < LT_EMITTER_CELL_GROUPS; slot++)
		{
			lt_emitter_cell_groups[cell][slot] = slot < kept ? chosen[slot] : -1;
			lt_emitter_cell_weights[cell][slot] = slot < kept ? weights[slot] : 0.0f;
		}
		lt_emitter_cell_write(cell, texels, NULL);
	}
	free(groups);
	lt.emitter_grid[0] = low[0];
	lt.emitter_grid[1] = low[1];
	lt.emitter_grid[2] = low[2];
	lt.emitter_grid[3] = 1.0f / size;
	lt.emitter_counts[0] = dims[0];
	lt.emitter_counts[1] = dims[1];
	lt.emitter_counts[2] = dims[2];
	lt.emitter_counts[3] = group_count;
	lt.emitter_bases[0] = triangle_base;
	lt.emitter_bases[1] = cell_base;
	lt.emitter_bases[2] = count;
	lt.emitter_bases[3] = 0;
	lt.emitter_solved = solved;
	lt.emitter_uploaded = 0;
	lt.emitter_seen = 0;
	host_logf(HOST_LOG_INFO, "vulkan: light transport: the level's light sources as lights: %d triangles, %d groups "
		"(power %.3g), a grid of %dx%dx%d cells of %.2f wu", count, group_count, (double)total, dims[0], dims[1],
		dims[2], (double)size);
}

/* the forward receivers' lamps (the first-person weapon, the blended and
self-lit passes, which the pass's samples do not reach: xgpu_spirv.c's
lt_forward_light): the LT_LAMPS flat groups that light the eye's cell most
(its chances' weights, visibility in them), each a one-sided Lambertian disk
of its area at its middle facing its axis, its radiance the panel's power
(lt/e1.frag's PANEL: L r^2 / (r^2 + d^2) on its axis, the disk's light) */
static void lt_lamp_rows(const float eye[3])
{
	int cell = -1, axis, slot, lamp, taken[LT_LAMPS], count = 0;
	float best[LT_LAMPS];

	for (axis = 0, cell = 0; axis < 3; axis++)
	{
		int c = (int)floorf((eye[axis] - lt.emitter_grid[axis]) * lt.emitter_grid[3]);

		if (c < 0 || c >= lt.emitter_counts[axis])
			return;
		cell += c * (axis == 0 ? 1 : axis == 1 ? lt.emitter_counts[0] : lt.emitter_counts[0] * lt.emitter_counts[1]);
	}
	for (slot = 0; slot < LT_EMITTER_CELL_GROUPS; slot++)
	{
		int group = lt_emitter_cell_groups[cell][slot], at;
		float w = lt_emitter_cell_final[cell][slot];

		if (group < 0 || group >= LT_EMITTER_GROUPS_MAXIMUM || !lt_emitter_group_info[group].flat || !(w > 0.0f))
			continue;
		if (count == LT_LAMPS && w <= best[count - 1])
			continue;
		at = count < LT_LAMPS ? count++ : count - 1;
		while (at > 0 && best[at - 1] < w)
		{
			best[at] = best[at - 1];
			taken[at] = taken[at - 1];
			at--;
		}
		best[at] = w;
		taken[at] = group;
	}
	for (lamp = 0; lamp < count; lamp++)
	{
		float (*t)[4] = lt.texels[LT_LAMP_ROW + lamp];
		const float *f = lt_emitter_group_info[taken[lamp]].axis;
		float up[3], left[3], length;

		/* (any frame about its axis: the disk is round) */
		if (fabsf(f[2]) < 0.9f)
			lt_emitter_cross(f, (const float[3]){ 0.0f, 0.0f, 1.0f }, up);
		else
			lt_emitter_cross(f, (const float[3]){ 1.0f, 0.0f, 0.0f }, up);
		length = sqrtf(up[0] * up[0] + up[1] * up[1] + up[2] * up[2]);
		for (axis = 0; axis < 3; axis++)
			up[axis] /= length;
		lt_emitter_cross(f, up, left);
		lt_set(t[0], lt_emitter_group_info[taken[lamp]].middle[0], lt_emitter_group_info[taken[lamp]].middle[1],
			lt_emitter_group_info[taken[lamp]].middle[2], sqrtf(lt_emitter_group_info[taken[lamp]].area / 3.14159265f));
		lt_set(t[1], f[0], f[1], f[2], 0.0f);
		lt_set(t[2], up[0], up[1], up[2], -1.0f);
		lt_set(t[3], left[0], left[1], left[2], -1.0f);
		lt_set(t[4], lt_emitter_group_info[taken[lamp]].radiance[0], lt_emitter_group_info[taken[lamp]].radiance[1],
			lt_emitter_group_info[taken[lamp]].radiance[2], (float)LT_KIND_PANEL);
		lt_set(t[5], 0.0f, -1.0f, 0.0f, 0.0f);
		lt_set(t[6], -1.0f, -1.0f, 0.0f, 0.0f);
	}
}

/* the frame's object lamps into the table's last rows (LT_OBJECT_LAMP_ROW):
their count (0 none) */
static float lt_object_lamp_texels[LT_OBJECT_LAMPS * 4][4];

static int lt_object_lamp_rows(const float eye[3])
{
	float (*texels)[4] = lt_object_lamp_texels;
	const struct xgpu_vulkan_lt_object_lamp *lamps;
	float total = 0.0f, running = 0.0f, power[LT_OBJECT_LAMPS], area[LT_OBJECT_LAMPS];
	int count, index, axis, used = 0;

	lamps = xgpu_vulkan_lt_object_lamps(xgpu_vulkan_lt_lights_window(), &count);
	if (!lamps || count <= 0 || !lt.table)
		return 0;
	if (count > LT_OBJECT_LAMPS)
		count = LT_OBJECT_LAMPS;
	for (index = 0; index < count; index++)
	{
		const struct xgpu_vulkan_lt_object_lamp *lamp = &lamps[index];
		float e1[3], e2[3], normal[3];

		for (axis = 0; axis < 3; axis++)
		{
			e1[axis] = lamp->corners[3 + axis] - lamp->corners[axis];
			e2[axis] = lamp->corners[6 + axis] - lamp->corners[axis];
		}
		lt_emitter_cross(e1, e2, normal);
		area[index] = 0.5f * sqrtf(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
		/* (drawn by its power over its distance squared from the eye, no
		nearer than its size: a far Pelican's bright strips do not take the
		candidates from a near shield; the pass divides by the chance) */
		{
			float to[3], d2;

			for (axis = 0; axis < 3; axis++)
				to[axis] = (lamp->corners[axis] + lamp->corners[3 + axis] + lamp->corners[6 + axis]) / 3.0f - eye[axis];
			d2 = to[0] * to[0] + to[1] * to[1] + to[2] * to[2];
			power[index] = (0.2126f * lamp->radiance[0] + 0.7152f * lamp->radiance[1] + 0.0722f * lamp->radiance[2]) *
				area[index] / (d2 > area[index] ? d2 : area[index]) * (lamp->two_sided ? 2.0f : 1.0f);
		}
		if (!(power[index] > 0.0f) || !isfinite(power[index]))
			power[index] = 0.0f;
		total += power[index];
	}
	if (!(total > 0.0f))
		return 0;
	for (index = 0; index < count; index++)
	{
		const struct xgpu_vulkan_lt_object_lamp *lamp = &lamps[index];

		running += power[index];
		lt_set(texels[4 * index], lamp->corners[0], lamp->corners[1], lamp->corners[2],
			index == count - 1 ? 1.0f : running / total);
		lt_set(texels[4 * index + 1], lamp->corners[3] - lamp->corners[0], lamp->corners[4] - lamp->corners[1],
			lamp->corners[5] - lamp->corners[2], area[index]);
		/* (w: its owner (the ray-traced scene's instance of its object) x
		4, plus 2 an additive part's, plus 1 two-sided: lt/e1.frag's
		object_lamp_sample) */
		lt_set(texels[4 * index + 2], lamp->corners[6] - lamp->corners[0], lamp->corners[7] - lamp->corners[1],
			lamp->corners[8] - lamp->corners[2], (float)(lamp->owner & 0xFFFFFu) * 4.0f + (lamp->additive ? 2.0f : 0.0f) +
			(lamp->two_sided ? 1.0f : 0.0f));
		lt_set(texels[4 * index + 3], lamp->radiance[0], lamp->radiance[1], lamp->radiance[2], power[index] / total);
	}
	used = (4 * count + LT_TABLE_TEXELS - 1) / LT_TABLE_TEXELS;
	xgpu_vulkan_image_upload(lt.table, 0, 0, 0, LT_OBJECT_LAMP_ROW, 0, LT_TABLE_TEXELS, (uint32_t)used, 1, texels,
		LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * (uint32_t)used * 16);
	return count;
}

/* the frame's object lamps (lt_object_lamp_rows' texels, count of them)
and the frame before's, each window's, into the forward table's rows past
its halves (LT_HALVES_LAMP_ROW): the denoiser's deterministic gradients
take their unshadowed light by both frames' (lt/denoise_gradient.frag), so
that a lamp's light that changes (a shield's shimmer, a Pelican flying)
relights the history instead of cutting it as noise */
static int lt_object_lamps_before;

/* each window's object lamps, this frame's and the frame before's
(lt_object_lamp_halves: frame-to-frame state, lt_restart and the
checkpoints') */
static float lt_object_lamp_kept[4][1 + 2 * LT_OBJECT_LAMP_ROWS][LT_TABLE_TEXELS][4];

/* an open-addressed table of keys to rows (2048 slots, -1 empty) */
#define LT_DI_HASH 2048
static int lt_di_hash_rows[LT_DI_HASH];
static uint64_t lt_di_hash_keys[LT_DI_HASH];

static unsigned lt_di_slot(uint64_t key)
{
	key ^= key >> 31;
	key *= 0x9e3779b97f4a7c15ull;
	return (unsigned)(key >> 40) & (LT_DI_HASH - 1);
}

static void lt_di_hash(const uint64_t *keys, int count)
{
	int index;

	memset(lt_di_hash_rows, 0xff, sizeof(lt_di_hash_rows));
	for (index = 0; index < count; index++)
	{
		unsigned slot = lt_di_slot(keys[index]);

		while (lt_di_hash_rows[slot] >= 0 && lt_di_hash_keys[slot] != keys[index])
			slot = (slot + 1) & (LT_DI_HASH - 1);
		if (lt_di_hash_rows[slot] < 0)
		{
			lt_di_hash_rows[slot] = index;
			lt_di_hash_keys[slot] = keys[index];
		}
	}
}

static int lt_di_find(uint64_t key)
{
	unsigned slot = lt_di_slot(key);

	while (lt_di_hash_rows[slot] >= 0)
	{
		if (lt_di_hash_keys[slot] == key)
			return lt_di_hash_rows[slot];
		slot = (slot + 1) & (LT_DI_HASH - 1);
	}
	return -1;
}

/* (HALO_LT_DI=unified: each window's lamps' stable keys this frame, and
the frame before's lamps (owner, middle, key)). A lamp's index among the
world's lamps is no identity: an object's count of lamps changes from frame
to frame (a shield's stages, worked out on the CPU each frame), and every
lamp after it moves. A lamp is the frame before's lamp of the same owner
whose middle is nearest it, within its own size and LT_LAMP_REACH (an
object moves a little in a frame), each taken once; else a new key. The
reservoirs (lt_di_frame) and the deterministic gradients' halves
(lt_object_lamp_halves) both go by these keys */
#define LT_LAMP_REACH 0.25f
static uint32_t lt_lamp_keys[4][LT_OBJECT_LAMPS];
static int lt_lamp_key_count[4];
static struct
{
	uint32_t owner, key;
	float middle[3];
} lt_lamp_was[4][LT_OBJECT_LAMPS];
static int lt_lamp_was_count[4];
static uint32_t lt_lamp_next_key;

/* (lt_lamp_keys_make's search, without walking every lamp of the frame
before for each of this frame's. A lamp's match is the one of its owner's
nearest it, within its reach, the first in the list's order where two are
as near (the walk of the whole list kept the first strictly nearer). The
frame before's lamps are sorted by owner, then along x (then by their
place in the list); a lamp's search starts where its own x falls among its
owner's and goes out both ways, and stops a way where the square of the x
difference alone is more than the nearest found so far: the squared
distance, a sum of non-negative squares each rounded up or down as the
numbers go, is never less than its x term, and that term only grows going
out from the lamp's x, so no lamp past it is as near. The lamps found are
those the whole walk found: the same keys. A lamp of the frame before whose
x is not finite is never as near as a reach (its distance is not a number
or infinite) and is left out; a lamp whose middle or reach is not finite
walks its owner's lamps as before) */
static float lt_lamp_distance2(const float a[3], const float b[3])
{
	float d2 = 0.0f;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		float d = a[axis] - b[axis];

		d2 += d * d;
	}
	return d2;
}

static int lt_lamp_sorted_window;

static int lt_lamp_sorted_order(const void *a, const void *b)
{
	int x = *(const int *)a, y = *(const int *)b;
	uint32_t owner_x = lt_lamp_was[lt_lamp_sorted_window][x].owner, owner_y = lt_lamp_was[lt_lamp_sorted_window][y].owner;
	float at_x = lt_lamp_was[lt_lamp_sorted_window][x].middle[0], at_y = lt_lamp_was[lt_lamp_sorted_window][y].middle[0];

	if (owner_x != owner_y)
		return owner_x < owner_y ? -1 : 1;
	if (at_x != at_y)
		return at_x < at_y ? -1 : 1;
	return x - y;
}

/* (a candidate weighed: the nearer, or as near and earlier in the list) */
#define LT_LAMP_WEIGH(was) \
	do \
	{ \
		float d2_ = lt_lamp_distance2(middle, lt_lamp_was[window][was].middle); \
		\
		if (d2_ < best || (d2_ == best && found >= 0 && (was) < found)) \
		{ \
			best = d2_; \
			found = (was); \
		} \
	} while (0)

static void lt_lamp_keys_make(int window, const struct xgpu_vulkan_lt_object_lamp *lamps, int count)
{
	static unsigned char taken[LT_OBJECT_LAMPS];
	static float middles[LT_OBJECT_LAMPS][3];
	static int sorted[LT_OBJECT_LAMPS];
	int lamp, was, axis, was_count = lt_lamp_was_count[window], sorted_count = 0;

	memset(taken, 0, sizeof(taken));
	for (was = 0; was < was_count; was++)
	{
		if (isfinite(lt_lamp_was[window][was].middle[0]))
			sorted[sorted_count++] = was;
	}
	lt_lamp_sorted_window = window;
	qsort(sorted, (size_t)sorted_count, sizeof(sorted[0]), lt_lamp_sorted_order);
	for (lamp = 0; lamp < count; lamp++)
	{
		const float *c = lamps[lamp].corners;
		const float *middle = middles[lamp];
		uint32_t owner = lamps[lamp].owner;
		float reach = 0.0f, best;
		int found = -1;

		for (axis = 0; axis < 3; axis++)
		{
			float e1 = c[3 + axis] - c[axis], e2 = c[6 + axis] - c[axis];

			middles[lamp][axis] = (c[axis] + c[3 + axis] + c[6 + axis]) / 3.0f;
			reach += e1 * e1 + e2 * e2;
		}
		reach = sqrtf(reach) + LT_LAMP_REACH;
		best = reach * reach;
		if (isfinite(middle[0]) && isfinite(best))
		{
			int low = 0, high = sorted_count, first, at;

			/* (the owner's run, and the first of it at or past the lamp's x) */
			while (low < high)
			{
				int mid = (low + high) / 2;

				if (lt_lamp_was[window][sorted[mid]].owner < owner)
					low = mid + 1;
				else
					high = mid;
			}
			first = low;
			high = sorted_count;
			while (low < high)
			{
				int mid = (low + high) / 2;
				uint32_t mid_owner = lt_lamp_was[window][sorted[mid]].owner;

				if (mid_owner < owner || (mid_owner == owner && lt_lamp_was[window][sorted[mid]].middle[0] < middle[0]))
					low = mid + 1;
				else
					high = mid;
			}
			for (at = low; at < sorted_count && lt_lamp_was[window][sorted[at]].owner == owner; at++)
			{
				float d = middle[0] - lt_lamp_was[window][sorted[at]].middle[0];

				if (d * d > best)
					break;
				if (!taken[sorted[at]])
					LT_LAMP_WEIGH(sorted[at]);
			}
			for (at = low - 1; at >= first; at--)
			{
				float d = middle[0] - lt_lamp_was[window][sorted[at]].middle[0];

				if (d * d > best)
					break;
				if (!taken[sorted[at]])
					LT_LAMP_WEIGH(sorted[at]);
			}
		}
		else
		{
			for (was = 0; was < was_count; was++)
			{
				if (taken[was] || lt_lamp_was[window][was].owner != owner)
					continue;
				LT_LAMP_WEIGH(was);
			}
		}
		if (found >= 0)
			taken[found] = 1;
		lt_lamp_keys[window][lamp] = found >= 0 ? lt_lamp_was[window][found].key : ++lt_lamp_next_key;
	}
	for (lamp = 0; lamp < count; lamp++)
	{
		memcpy(lt_lamp_was[window][lamp].middle, middles[lamp], sizeof(middles[lamp]));
		lt_lamp_was[window][lamp].owner = lamps[lamp].owner;
		lt_lamp_was[window][lamp].key = lt_lamp_keys[window][lamp];
	}
	lt_lamp_key_count[window] = count;
	lt_lamp_was_count[window] = count;
}
#undef LT_LAMP_WEIGH

/* (the default; HALO_LT_DI=old off: each window's lamps the frame before as they were,
and their keys (owner, index in the world), for the halves matched by
them: lt_object_lamp_halves) */
static float lt_object_lamp_was[4][LT_OBJECT_LAMPS * 4][4];
static uint64_t lt_object_lamp_was_keys[4][LT_OBJECT_LAMPS];
static int lt_object_lamp_was_count[4];

/* (lt_restart's: no lamps the frame before, as at the stream's start) */
static void lt_object_lamps_restart(void)
{
	memset(lt_object_lamp_was_count, 0, sizeof(lt_object_lamp_was_count));
	memset(lt_lamp_was_count, 0, sizeof(lt_lamp_was_count));
	memset(lt_lamp_key_count, 0, sizeof(lt_lamp_key_count));
	memset(lt_object_lamp_kept, 0, sizeof(lt_object_lamp_kept));
	memset(lt_object_lamp_texels, 0, sizeof(lt_object_lamp_texels));
	lt_object_lamps_before = 0;
}

static void lt_object_lamp_halves(int count)
{
	float (*halves)[1 + 2 * LT_OBJECT_LAMP_ROWS][LT_TABLE_TEXELS][4] = lt_object_lamp_kept;
	int window = xgpu_vulkan_lt_lights_window();
	float (*rows)[LT_TABLE_TEXELS][4];

	if (window < 0 || window >= 4)
		window = 0;
	rows = halves[window];
	memcpy(rows[1 + LT_OBJECT_LAMP_ROWS], rows[1], sizeof(float) * LT_OBJECT_LAMP_ROWS * LT_TABLE_TEXELS * 4);
	rows[0][0][1] = rows[0][0][0];
	if (count < 0)
		count = 0;
	if (count > LT_OBJECT_LAMPS)
		count = LT_OBJECT_LAMPS;
	if (count > 0)
		memcpy(rows[1], lt_object_lamp_texels, sizeof(float) * 4 * 4 * (size_t)count);
	rows[0][0][0] = (float)count;
	/* (the default; HALO_LT_DI=old off: the frame before's half matched to this frame's
	lamps by their keys, so that a lamp entering or leaving the list the
	game sends (its 512 that matter most to the view) is not read as its
	light changing (~/dev/rt2-unified-design.md's flicker addendum): each of
	this frame's lamps the frame before as it was, or as it is now where it
	was not sent; a lamp that left in neither half) */
	if (lt.di_on)
	{
		const struct xgpu_vulkan_lt_object_lamp *lamps;
		static uint64_t keys[LT_OBJECT_LAMPS];
		float (*matched)[4] = &rows[1 + LT_OBJECT_LAMP_ROWS][0];
		int listed, lamp;

		lamps = xgpu_vulkan_lt_object_lamps(window, &listed);
		lt_lamp_keys_make(window, lamps, lamps && listed < count ? listed : count);
		for (lamp = 0; lamp < count; lamp++)
			keys[lamp] = lamp < lt_lamp_key_count[window] ? lt_lamp_keys[window][lamp] : ~(uint64_t)lamp;
		lt_di_hash(lt_object_lamp_was_keys[window], lt_object_lamp_was_count[window]);
		for (lamp = 0; lamp < count; lamp++)
		{
			int was = lt_di_find(keys[lamp]);

			memcpy(matched[4 * lamp], was >= 0 ? lt_object_lamp_was[window][4 * was] : lt_object_lamp_texels[4 * lamp],
				sizeof(float) * 4 * 4);
		}
		rows[0][0][1] = (float)count;
		memcpy(lt_object_lamp_was[window], lt_object_lamp_texels, sizeof(float) * 4 * 4 * (size_t)count);
		memcpy(lt_object_lamp_was_keys[window], keys, sizeof(keys[0]) * (size_t)count);
		lt_object_lamp_was_count[window] = count;
	}
	/* (the frame before's into the pass's table too, for its re-shade) */
	lt_object_lamps_before = (int)rows[0][0][1];
	if (lt.table && lt_object_lamps_before > 0)
		xgpu_vulkan_image_upload(lt.table, 0, 0, 0, LT_OBJECT_LAMP_BEFORE_ROW, 0, LT_TABLE_TEXELS,
			(uint32_t)((4 * lt_object_lamps_before + LT_TABLE_TEXELS - 1) / LT_TABLE_TEXELS), 1, rows[1 + LT_OBJECT_LAMP_ROWS],
			LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * 16 * (uint32_t)((4 * lt_object_lamps_before + LT_TABLE_TEXELS - 1) /
			LT_TABLE_TEXELS));
	if (lt.forward_table)
		xgpu_vulkan_image_upload(lt.forward_table, 0, 0, 0, LT_HALVES_LAMP_ROW, 0, LT_TABLE_TEXELS,
			1 + 2 * LT_OBJECT_LAMP_ROWS, 1, rows, LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * (1 + 2 * LT_OBJECT_LAMP_ROWS) * 16);
}

/* a level lit live: whether a sky record is the tag's stand-in for the
visible sky's light, the dome (its outdoor ambient radiosity) or a fill (a
sky light LT_SKY_FILL_NARROWEST wide or wider: b30's 50 degree blue
zenith). The lightmap tool never saw the sky the game draws; these were its
model of it. With the pass the sky map is that light (xgpu_vulkan_lt_sky.c:
the sky as drawn, a ray that leaves the scene sees it, lt/e1.frag's
sky_direct samples it), so the stand-ins are no light of the pass's:
counted too, they would light the scene twice. A deliberate departure from
the bake, which the tool lit by them. The narrow suns stay: the sky draws
its sun as a disk of at most 1, not its light. HALO_LT_SKY_LIGHT=0
(comparing, lt.sky_light): the stand-ins kept and the map no light,
master's light before the sky was */
static int lt_sky_stand_in(const struct xgpu_stream_lt_light *light)
{
	return lt.sky_light && (light->flags & XGPU_LT_LIGHT_REAL_SKY) &&
		((light->flags & XGPU_LT_LIGHT_SKY_DOME) || light->angular_diameter >= LT_SKY_FILL_NARROWEST);
}

/* the fog's reference light (lt/fog.glsl's fog_step_scatter): the
open-air, unshadowed e0 the sky's own lights give, in the pass's units,
from the list's records as the pass's sun rows take them
(lt_lights_build.c's powers, the k of each kind there: one definition).
Halo's fog colour is a lit colour (the sky tags' fog colours track their
own maps' light): the colour of open air in that light. So a step scatters
the colour x (its own e0 / this): relative light, not an albedo. The
ratio colour / this tops 1 on several maps (b30's blue 1.5, b40 2.1): the
air is also lit by the visible sky (a blue sky makes blue haze), which the
tag's lights here leave out, so it is not clamped. A sun's row lights a
plane by its power x the cosine at its axis (lt/indirect.glsl's
suns_rows), so over every normal its e0 is power / 4. The visible sky's
(the dome's and the fills' in the tag: lt_sky_stand_in) is the sky map's,
added by the shader (lt/indirect.glsl's fog_reference). Taken before the
workbench's kinds are turned off, so the medium stays the same. The rows'
first LT_SUNS only, as the pass has them; zero where the level is not lit
live (the shader then reads the colour as lit by e0 = 1, as before) */
static void lt_fog_sky(const struct xgpu_stream_lt_light *list, int listed)
{
	float e0[3] = { 0.0f, 0.0f, 0.0f };
	int index, suns = 0, channel;

	for (index = 0; index < listed && suns < LT_SUNS; index++)
	{
		const struct xgpu_stream_lt_light *light = &list[index];
		float share;

		/* (counted as lt_table keeps them: the fills that stand in for the
		sky no row, the dome's row its mark alone, no light) */
		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL || !(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT) ||
			(lt_sky_stand_in(light) && !(light->flags & XGPU_LT_LIGHT_SKY_DOME)))
			continue;
		suns++;
		if (!(light->flags & XGPU_LT_LIGHT_REAL_SKY) || lt_sky_stand_in(light))
			continue;
		share = light->flags & XGPU_LT_LIGHT_SKY_DOME ? 0.5f : 0.25f;
		for (channel = 0; channel < 3; channel++)
			e0[channel] += light->power[channel] * share;
	}
	xgpu_vulkan_lt_fog_sky(e0);
}

/* (the table's and the forward table's images as last uploaded, and what
the table holds: lt_table uploads only what changed) */
static float lt_table_sent[LT_PASS_ROWS][LT_TABLE_TEXELS][4];
static const struct xgpu_vulkan_image *lt_table_uploaded, *lt_forward_uploaded;

/* the frame's light table into lt.texels (and the GPU's), its rows' and
suns' counts into params; skip: the view's shadowed flashlight's index in
the block (-1 none), E1's own */
static void lt_table(const unsigned char *cells, const struct xgpu_dynamic_lights_block *block, int skip,
	struct lt_params *params)
{
	const struct xgpu_stream_lt_light *list;
	const uint32_t *panels = lt_texel(cells, XGPU_DYNAMIC_LIGHTS_PANELS);
	int listed, rows = (int)block->grid[0][3], row, suns = 0, index, now, before, real = 0;
	struct xgpu_vulkan_image_description description;

	lt_settings();
	list = xgpu_vulkan_lt_lights(xgpu_vulkan_lt_lights_window(), &listed, NULL);
	if (rows < 0)
		rows = 0;
	if (rows > XGPU_DYNAMIC_LIGHTS_MAXIMUM)
		rows = XGPU_DYNAMIC_LIGHTS_MAXIMUM;
	now = lt.ids_current ^= 1;
	before = now ^ 1;
	memcpy(lt.previous_texels, lt.texels, sizeof(lt.texels));
	memset(lt.first_person, 0, sizeof(lt.first_person));
	lt.previous_rows = lt.rows[before];
	memset(lt.texels, 0, sizeof(lt.texels));
	memset(lt.ids[now], 0, sizeof(lt.ids[now]));
	for (row = 0; row < LT_TABLE_ROWS; row++)
	{
		lt.texels[row][4][3] = (float)LT_KIND_SKIP;
		lt.texels[row][6][0] = lt.texels[row][6][1] = -1.0f;
	}
	lt.gel_frame++;
	for (row = 0; row < rows && lt.only != 1; row++)
	{
		const float *position = block->position[row];
		const struct xgpu_stream_lt_light *light;
		float (*t)[4] = lt.texels[row];
		int kind;

		/* (a light of no colour. A models-only light (w below 0: a spot's
		or a gel's, whose structure light the classic game draws in its gel
		pass) is lit here as every other: with the pass on, the compose
		leaves that gel pass out and lights the models itself) */
		if (row == skip || !(fabsf(position[3]) > 0.0f) || !(block->color[row][0] > 0.0f || block->color[row][1] > 0.0f ||
			block->color[row][2] > 0.0f))
			continue;
		light = lt_record(list, listed, position);
		lt_row_flags[row] = light ? light->flags | (light->object == 0xffffffffu ? 0x80000000u : 0u) : 0u;
		lt_row_object[row] = light ? light->object : 0xffffffffu;
		lt_row_owner[row] = light ? light->owner : 0u;
		if (lt.only == 3)
		{
			int kept = 0;

			for (index = 0; light && index < lt.only_ids; index++)
				kept |= light->id[0] == lt.only_id[index];
			if (!kept)
				continue;
		}
		if (light)
		{
			int gel = lt_gel(light);

			if (gel < 0)
				continue;
			kind = light->kind == XGPU_LT_LIGHT_SPOT ? LT_KIND_SPOT : light->kind == XGPU_LT_LIGHT_PANEL ?
				LT_KIND_PANEL : LT_KIND_POINT;
			lt_set(t[0], light->emitter[0], light->emitter[1], light->emitter[2], light->emitter_radius);
			lt_set(t[1], light->forward[0], light->forward[1], light->forward[2],
				light->range > 0.0f ? 1.0f / light->range : 0.0f);
			lt_set(t[2], light->up[0], light->up[1], light->up[2], light->cone_inner);
			lt_set(t[3], light->left[0], light->left[1], light->left[2], light->cone_outer);
			lt_power(light, kind, t[4]);
			/* (w: the instance the light leaves unlit, 0 none: its owner,
			where its tag says "don't light own object" (a Covenant door's
			light, inside the door: the original leaves it out of the
			object's lights) or where it is a projectile's (a plasma bolt,
			a needle: the glowing thing is the light, so a ray that meets
			it has met the light, lt/indirect.glsl's direct_one). Its
			instance among the ray-traced scene's: world_rt_owner's
			arithmetic on the object's handle for records made before
			lt_lights.c gave every light its owner) */
			lt_set(t[5], (float)light->owner, light->gel_slot < XGPU_LT_GEL_TEXTURE ? (float)light->gel_slot : -1.0f,
				light->gel_width,
				(light->flags & (XGPU_LT_LIGHT_PROJECTILE | XGPU_LT_LIGHT_NOT_OWN_OBJECT)) &&
				(light->owner || light->object != 0xffffffffu) ?
				(float)(light->owner ? light->owner : (light->object & 0xFFFFu) + 1u) : 0.0f);
			/* (z: its gel's entry plus 1 among the pass's cube maps, 0 none:
			lt/e1.frag's gel_cube, in its frame (texels 1 to 3) from its
			position) */
			t[6][2] = (float)gel;
			lt.first_person[row] = (light->flags & XGPU_LT_LIGHT_FIRST_PERSON) != 0;
			lt.ids[now][row][0] = light->id[0];
			lt.ids[now][row][1] = light->id[1] | 1u << 23;
			/* (its stable id, 20 bits of it: the radiance cache's light-id
			hash, lt/indirect.glsl) */
			t[7][0] = (float)((light->id[0] ^ light->id[1] * 0x9e3779b9u) & 0xFFFFFu);
			/* (w: the instance of the object it is on, 0 none: its shadow
			rays leave it out, as its owner (its top parent) is: a light on an
			attached part (a burning wreck's flames) sits inside that part.
			world_rt_owner's arithmetic on the handle, as the scene's
			instances have it) */
			t[7][3] = light->object != 0xffffffffu ? (float)((light->object & 0xFFFFu) + 1u) : 0.0f;
		}
		else
		{
			/* (the block alone: its cone (scale, offset: cos's ramp), its
			colour, lt_lights.c's disk) */
			float reach = 1.0f / fabsf(position[3]), disk = reach * LT_DISK_SCALE, scale = block->cone[row][3];
			const float *axis = block->cone[row];

			disk = disk < LT_DISK_LEAST ? LT_DISK_LEAST : disk > LT_DISK_MOST ? LT_DISK_MOST : disk;
			kind = panels[row >> 5] & (1u << (row & 31)) ? LT_KIND_PANEL : scale > 0.0f ? LT_KIND_SPOT : LT_KIND_POINT;
			lt_set(t[0], position[0], position[1], position[2], kind == LT_KIND_PANEL && block->color[row][3] > 0.0f ?
				sqrtf(block->color[row][3]) : disk);
			lt_set(t[1], axis[0], axis[1], axis[2], fabsf(position[3]));
			{
				/* (an up and a left about the axis) */
				float ux = fabsf(axis[2]) < 0.9f ? 0.0f : 1.0f, uz = 1.0f - ux;
				float lx = axis[1] * uz, ly = axis[2] * ux - axis[0] * uz, lz = -axis[1] * ux;
				float length = sqrtf(lx * lx + ly * ly + lz * lz);

				length = length > 0.0f ? 1.0f / length : 0.0f;
				lx *= length;
				ly *= length;
				lz *= length;
				lt_set(t[3], lx, ly, lz, kind == LT_KIND_SPOT ? -block->color[row][3] / scale : -1.0f);
				lt_set(t[2], ly * axis[2] - lz * axis[1], lz * axis[0] - lx * axis[2], lx * axis[1] - ly * axis[0],
					kind == LT_KIND_SPOT ? -block->color[row][3] / scale + 1.0f / scale : -1.0f);
			}
			lt_set(t[4], block->color[row][0], block->color[row][1], block->color[row][2], 0.0f);
			/* (no id: its row's, for the cache's light-id hash) */
			t[7][0] = (float)(0x80000u | (unsigned)row);
			t[7][3] = 0.0f;
			if (lt.kind_off[kind])
				for (index = 0; index < 3; index++)
					t[4][index] = 0.0f;
			lt_set(t[5], 0.0f, -1.0f, 0.0f, 0.0f);
		}
		t[4][3] = (float)kind;
	}
	/* (the gels named, in the hit set before the pass draws) */
	xgpu_vulkan_rt_gels(lt.gels);
	lt_fog_sky(list, listed);
	for (index = 0; index < listed && suns < LT_SUNS && lt.sun_on && lt.only != 3; index++)
	{
		const struct xgpu_stream_lt_light *light = &list[index];
		float (*t)[4] = lt.texels[LT_SUN_ROW + suns];

		if (light->kind != XGPU_LT_LIGHT_DIRECTIONAL || !(light->flags & XGPU_LT_LIGHT_LIGHTMAP_DIRECT))
			continue;
		/* (the fills: the sky map's light, lt_sky_stand_in; the dome's row
		kept, its light none, as the mark of a level lit live that the
		forward receivers read, xgpu_spirv.c's lt_forward_sky, which light
		by the sky map too) */
		if (lt_sky_stand_in(light) && !(light->flags & XGPU_LT_LIGHT_SKY_DOME))
		{
			real = 1;
			continue;
		}
		lt_set(t[1], light->forward[0], light->forward[1], light->forward[2], 0.0f);
		lt_set(t[2], light->up[0], light->up[1], light->up[2], -1.0f);
		lt_set(t[3], light->left[0], light->left[1], light->left[2], -1.0f);
		/* (a level lit live: the record's power, its own k (the sky's whole
		light, lt_lights.c's real k), the dome among them) */
		if (light->flags & XGPU_LT_LIGHT_REAL_SKY)
		{
			/* (HALO_LT_KIND_OFF's sun, fill or dome, checking: the
			workbench's terms) */
			int kind = light->flags & XGPU_LT_LIGHT_SKY_DOME ? LT_KIND_SCALE_DOME :
				light->angular_diameter >= LT_SKY_FILL_NARROWEST ? 4 : 3;
			float k = lt.kind_off[kind] || lt_sky_stand_in(light) ? 0.0f : 1.0f;

			lt_set(t[4], light->power[0] * k, light->power[1] * k, light->power[2] * k, 0.0f);
			real = 1;
		}
		else if (lt_real_replay() && light->power_scale > 0.0f)
		{
			/* (HALO_LT_REAL_SKY=1, checking a recording made before: its
			suns lit live by lt_lights.c's real k) */
			float k = (light->angular_diameter >= LT_SKY_FILL_NARROWEST ? LT_REAL_FILL_POWER_SCALE :
				LT_REAL_SUN_POWER_SCALE) / light->power_scale;

			lt_set(t[4], light->power[0] * k, light->power[1] * k, light->power[2] * k, 0.0f);
			real = 1;
		}
		else
			lt_power(light, light->angular_diameter >= LT_SKY_FILL_NARROWEST ? 4 : 3, t[4]);
		t[4][3] = (float)LT_KIND_DIRECTIONAL;
		lt_set(t[5], 0.0f, -1.0f, 0.0f, light->angular_diameter);
		suns++;
	}
	/* (a level lit live, every level with the pass on (lt_lights.c's
	lt_lights_real_sky): the list's records marked so, whatever lights it
	has, a level with no sky lights too; the suns' alone said it before) */
	for (index = 0; index < listed && !real; index++)
		real = (list[index].flags & XGPU_LT_LIGHT_REAL_SKY) != 0;
	/* (HALO_LT_REAL_SKY=1 on a recording made before: the sky's dome,
	HALO_LT_DOME's colour x power (b30's by default), by the real k) */
	if (real && lt_real_replay() && suns < LT_SUNS)
	{
		float (*t)[4] = lt.texels[LT_SUN_ROW + suns];
		float dome[3] = { 0.572549f * 0.12f, 0.552941f * 0.12f, 0.705882f * 0.12f };
		const char *given = getenv("HALO_LT_DOME");

		if (given)
			sscanf(given, "%f,%f,%f", &dome[0], &dome[1], &dome[2]);
		if (lt.kind_off[LT_KIND_SCALE_DOME])
			for (index = 0; index < 3; index++)
				dome[index] = 0.0f;
		lt_set(t[1], 0.0f, 0.0f, 1.0f, 0.0f);
		lt_set(t[2], 1.0f, 0.0f, 0.0f, -1.0f);
		lt_set(t[3], 0.0f, 1.0f, 0.0f, -1.0f);
		lt_set(t[4], dome[0] * LT_REAL_AMBIENT_POWER_SCALE, dome[1] * LT_REAL_AMBIENT_POWER_SCALE,
			dome[2] * LT_REAL_AMBIENT_POWER_SCALE, (float)LT_KIND_DIRECTIONAL);
		lt_set(t[5], 0.0f, -1.0f, 0.0f, 6.2831853f);
		suns++;
	}
	/* (the view's shadowed flashlight, E1's light (its parameters, lt_light),
	in its own row for the one light model's forward receivers, the pass's
	formula as a spot: the disk at the lamp, the gel from the game's light
	(its origin in texel 6), the range window by the light's radius, the
	linear power pow(colour, 2.2) by its record's power over that (the list's
	flux, lt_lights_build.c; none without a record), lamp.w the same; its
	block row marked so the forward receivers' classic sum leaves it out) */
	if (skip >= 0 && skip < rows)
	{
		float (*t)[4] = lt.texels[LT_FLASHLIGHT_ROW];
		const struct xgpu_stream_lt_light *record = lt_record(list, listed, block->position[skip]);

		params->lamp[3] = record ? record->power_scale : 0.0f;
		params->forward[3] = record ? record->emitter_radius : 0.0f;

		lt_set(t[0], params->lamp[0], params->lamp[1], params->lamp[2], params->forward[3]);
		lt_set(t[1], params->forward[0], params->forward[1], params->forward[2], fabsf(params->light[3]));
		lt_set(t[2], params->up[0], params->up[1], params->up[2], -1.0f);
		lt_set(t[3], params->left[0], params->left[1], params->left[2], -1.0f);
		for (index = 0; index < 3; index++)
			t[4][index] = powf(params->color[index] > 0.0f ? params->color[index] : 0.0f, 2.2f) * params->lamp[3];
		t[4][3] = (float)LT_KIND_SPOT;
		lt_set(t[5], (float)params->owners[0], 0.0f, params->color[3], 0.0f);
		lt_set(t[6], params->light[0], params->light[1], params->light[2], 1.0f);
	}
	/* (each light's row the frame before, by its stable id, and the
	other way: the reservoirs' temporal reuse) */
	for (row = 0; row < rows; row++)
	{
		int other;

		if (!lt.ids[now][row][1])
			continue;
		for (other = 0; other < lt.rows[before]; other++)
		{
			if (lt.ids[before][other][0] == lt.ids[now][row][0] && lt.ids[before][other][1] == lt.ids[now][row][1])
			{
				lt.texels[row][6][0] = (float)other;
				lt.texels[other][6][1] = (float)row;
				break;
			}
		}
	}
	lt.rows[now] = rows;
	/* (HALO_LT_TABLE_LOG=1, checking: each frame's lights as the pass has
	them, for a light's id to drop or measure) */
	{
		for (row = 0; lt.table_log && row < rows; row++)
			if (lt.texels[row][4][3] >= 0.0f)
				host_logf(HOST_LOG_WARN, "vulkan: light transport: table frame %.0f row %d id %08x %08x kind %.0f at "
					"%.2f %.2f %.2f emitter %.3f range %.2f power %.4f %.4f %.4f flags %08x object %08x owner %u "
					"shadow owner %.0f", (double)lt.ids_frame, row,
					lt.ids[now][row][0], lt.ids[now][row][1], (double)lt.texels[row][4][3],
					(double)lt.texels[row][0][0], (double)lt.texels[row][0][1], (double)lt.texels[row][0][2],
					(double)lt.texels[row][0][3], lt.texels[row][1][3] > 0.0f ? 1.0 / (double)lt.texels[row][1][3] : 0.0,
					(double)lt.texels[row][4][0], (double)lt.texels[row][4][1], (double)lt.texels[row][4][2],
					(unsigned)lt_row_flags[row], (unsigned)lt_row_object[row], (unsigned)lt_row_owner[row],
					(double)lt.texels[row][5][0]);
	}
	/* (the lights the pass lights: with no more than the 2 heroes, no
	reservoirs are drawn) */
	lt.handled = 0;
	for (row = 0; row < rows; row++)
		lt.handled += lt.texels[row][4][3] >= 0.0f;
	if (!lt.table)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA32F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		description.width = LT_TABLE_WIDTH;
		/* (the light sources' rows below the pass's) */
		description.height = LT_TABLE_HEIGHT;
		description.depth_or_layers = 1;
		description.levels = 1;
		lt.table = xgpu_vulkan_image_create(&description);
		lt.emitter_uploaded = 0;
		lt_table_uploaded = NULL;
	}
	/* (uploaded where its rows changed: a frame whose lights are the frame
	before's, as a still scene's are, leaves the image as it holds them, no
	copy and no barrier in the frame; the replay's checkpoints send each) */
	if (lt.table && (lt_table_uploaded != lt.table || xgpu_vulkan_rt_checkpoints_on() ||
		memcmp(lt_table_sent, lt.texels, sizeof(float) * 4u * LT_TABLE_TEXELS * LT_PASS_ROWS)))
	{
		xgpu_vulkan_image_upload(lt.table, 0, 0, 0, 0, 0, LT_TABLE_TEXELS, LT_PASS_ROWS, 1, lt.texels,
			LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * LT_PASS_ROWS * 16);
		memcpy(lt_table_sent, lt.texels, sizeof(float) * 4u * LT_TABLE_TEXELS * LT_PASS_ROWS);
		lt_table_uploaded = lt.table;
	}
	/* (the level's light sources, once a set) */
	lt_emitter_tables();
	if (lt.table && lt.emitter_counts[3] > 0 && !lt.emitter_uploaded)
	{
		uint32_t used = (uint32_t)((lt.emitter_bases[1] + LT_EMITTER_CELL_TEXELS * lt.emitter_counts[0] *
			lt.emitter_counts[1] * lt.emitter_counts[2]) / LT_TABLE_TEXELS);

		xgpu_vulkan_image_upload(lt.table, 0, 0, 0, LT_EMITTER_ROW, 0, LT_TABLE_TEXELS, used, 1, lt_emitter_texels,
			LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * used * 16);
		lt.emitter_uploaded = 1;
	}
	/* (the forward receivers' lamps, where the level is lit live by them) */
	if ((real || lt.emitter_solved) && lt.table && lt.emitter_counts[3] > 0 && lt.emitter_uploaded &&
		!lt.only)
		lt_lamp_rows(block->grid[0]);
	/* (the forward table: this frame's rows, then the frame before's) */
	if (!lt.forward_table)
	{
		memset(&description, 0, sizeof(description));
		description.type = XGPU_VULKAN_IMAGE_2D;
		description.format = XGPU_VULKAN_FORMAT_RGBA32F;
		description.usage = XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_COPIED;
		description.width = LT_TABLE_TEXELS;
		description.height = LT_HALVES_HEIGHT;
		description.depth_or_layers = 1;
		description.levels = 1;
		lt.forward_table = xgpu_vulkan_image_create(&description);
		lt_forward_uploaded = NULL;
	}
	if (lt.forward_table)
	{
		static float halves[2 * LT_TABLE_ROWS][LT_TABLE_TEXELS][4];
		static float sent[2 * LT_TABLE_ROWS][LT_TABLE_TEXELS][4];

		memcpy(halves, lt.texels, sizeof(lt.texels));
		memcpy(halves[LT_TABLE_ROWS], lt.previous_texels, sizeof(lt.previous_texels));
		/* (the block's row of the flashlight its own row lights: left out
		of the forward receivers' classic sum) */
		if (skip >= 0 && skip < rows)
			halves[skip][4][3] = (float)LT_KIND_FLASHLIGHT;
		for (row = 0; row < rows; row++)
			halves[row][7][1] = lt.first_person[row] ? 1.0f : 0.0f;
		/* (as the table: where it changed) */
		if (lt_forward_uploaded != lt.forward_table || xgpu_vulkan_rt_checkpoints_on() ||
			memcmp(sent, halves, sizeof(halves)))
		{
			xgpu_vulkan_image_upload(lt.forward_table, 0, 0, 0, 0, 0, LT_TABLE_TEXELS, 2 * LT_TABLE_ROWS, 1, halves,
				LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * 2 * LT_TABLE_ROWS * 16);
			memcpy(sent, halves, sizeof(halves));
			lt_forward_uploaded = lt.forward_table;
		}
	}
	/* (the forward receivers read it at the occlusion set's binding) */
	xgpu_vulkan_lt_table_set(lt.forward_table);
	memcpy(params->grid[0], block->grid[0], sizeof(params->grid[0]));
	memcpy(params->grid[1], block->grid[1], sizeof(params->grid[1]));
	params->lights[0] = lt.table ? rows : 0;
	/* (none with HALO_LT_ONLY: a light's or the flashlight's alone, for
	their checks) */
	params->lights[1] = lt.table && !lt.only ? suns : 0;
	params->lights[2] = (lt.only >= 2 ? 0 : LT_LIGHTS_FLASHLIGHT) | (lt.heroes_on ? LT_LIGHTS_HEROES : 0) |
		(lt.restir_on && (lt.handled > 2 || !lt.heroes_on) ? LT_LIGHTS_RESTIR : 0) |
		(real && lt.table && !lt.only ? LT_LIGHTS_REAL : 0) |
		(lt.table && lt.emitter_counts[3] > 0 && lt.emitter_uploaded && lt.emitter_solved ? LT_LIGHTS_REAL : 0);
	/* (the level's light sources, where its table has them and the level is
	lit live: elsewhere the lightmap holds their light already) */
	if ((params->lights[2] & LT_LIGHTS_REAL) && lt.table && lt.emitter_counts[3] > 0 && lt.emitter_uploaded &&
		!lt.only)
	{
		memcpy(params->emitter_grid, lt.emitter_grid, sizeof(params->emitter_grid));
		memcpy(params->emitter_counts, lt.emitter_counts, sizeof(params->emitter_counts));
		memcpy(params->emitter_bases, lt.emitter_bases, sizeof(params->emitter_bases));
	}
	/* (the objects' own lamps, in a level lit live: emitter_bases' w their
count, lt/e1.frag's object_lamp_sample) */
	params->emitter_bases[3] = (params->lights[2] & LT_LIGHTS_REAL) && !lt.only ? lt_object_lamp_rows(block->grid[0]) : 0;
	/* (HALO_LT_MASK's, checking) */
	if (lt.mask & LT_MASK_EMITTERS)
		params->emitter_counts[3] = 0;
	if (lt.mask & LT_MASK_OBJECTS)
		params->emitter_bases[3] = 0;
	lt_object_lamp_halves(params->emitter_bases[3]);
	lt.live = (params->lights[2] & LT_LIGHTS_REAL) != 0;
}

/* the view's shadowed flashlight's index in the block (-1 none) */
static int lt_flashlight_index(const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	const uint32_t *head = lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT + 1);
	const uint32_t *slots = lt_texel(cells, XGPU_DYNAMIC_LIGHTS_FLASHLIGHT);
	int light;

	if (!head[0] || head[0] > XGPU_DYNAMIC_LIGHTS_FLASHLIGHTS)
		return -1;
	light = (int)slots[head[0] - 1] - 1;
	return light >= 0 && light < (int)block->grid[0][3] && light < XGPU_DYNAMIC_LIGHTS_MAXIMUM ? light : -1;
}

/* a pass's triangle over rectangle of into: the pre-pass's inputs, the last
mean, the last frame's inputs; the uniforms, the lights, the occlusion's and
the hits' sets */
/* a draw's textures (the inputs, its history, the frame before's inputs, the
guides, the light table, the reservoirs) and its uniforms (the draw set's
range: the pass's, then the params at LT_PARAMS_OFFSET): lt_pass_draw's and
lt_di_wave's; FALSE where the upload has no room */
static int lt_pass_inputs(struct xgpu_vulkan_texture textures[XGPU_VULKAN_TEXTURES], struct xgpu_vulkan_range *range,
	const struct xgpu_world_ao_pass *uniforms, const struct lt_params *params, struct xgpu_vulkan_image *inputs,
	struct xgpu_vulkan_image *history, struct xgpu_vulkan_image *previous, struct xgpu_vulkan_image *guides,
	struct xgpu_vulkan_image *reservoirs)
{
	unsigned char *bytes;
	int stage;

	for (stage = 0; stage < 4; stage++)
	{
		textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		textures[stage].sampler = lt.sampler;
	}
	textures[0].image = inputs;
	textures[1].image = history;
	textures[2].image = previous;
	textures[3].image = guides ? guides : previous;
	/* (W2: the light table, the reservoirs; where there are none, an
	image of the pass's that the kernel then does not read) */
	for (stage = 4; stage < 6; stage++)
	{
		textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		textures[stage].sampler = lt.sampler;
	}
	textures[4].image = lt.table ? lt.table : history;
	textures[5].image = reservoirs ? reservoirs : history;
	/* (the draw set's uniforms' range, which the constants' share) */
	bytes = xgpu_vulkan_upload(192 * 16, 256, range);
	if (!bytes)
		return 0;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	memcpy(bytes + LT_PARAMS_OFFSET, params, sizeof(*params));
	return 1;
}

static void lt_pass_draw(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *uniforms, const struct lt_params *params,
	const struct xgpu_vulkan_pipeline_description *pass, struct xgpu_vulkan_image *inputs,
	struct xgpu_vulkan_image *history, struct xgpu_vulkan_image *previous, struct xgpu_vulkan_image *guides,
	struct xgpu_vulkan_image *reservoirs)
{
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;

	memset(&draw, 0, sizeof(draw));
	/* (the unified light's main draw with neither this frame's reservoirs
	nor the re-shade's kept ones draws RIS itself: e1_di_ris.frag, lt/di.glsl's
	main, whose own test this is) */
	if ((pass == &lt.di_pass || pass == &lt.di_guides) && !(((params->control[3] & LT_GRADIENT) == 0 &&
		(params->di[0] & LT_DI_REUSE)) || ((params->control[3] & LT_GRADIENT) && (params->di[0] & LT_DI_KEPT))))
		pass = pass == &lt.di_pass ? &lt.di_ris_pass : &lt.di_ris_guides;
	/* (made now and waited for where it is not yet, as the compose's: the
	frame's light is never left out for a pipeline still compiling, which
	left the compose without it; prepared as the map loads,
	xgpu_vulkan_lt_prepare) */
	draw.pipeline = xgpu_vulkan_pipeline(pass);
	if (!draw.pipeline)
		return;
	if (!lt_pass_inputs(draw.textures, &draw.uniforms, uniforms, params, inputs, history, previous, guides, reservoirs))
		return;
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	draw.dynamic_lights = 1;
	draw.kind[0] = LT_KIND;
	/* (HALO_VULKAN_DRAW_TIMES' sub-pass: R reservoirs (kind[2] 1 the level's
	light sources' half), F final, G the re-shade, V emitter visibility, M
	the main draw) */
	draw.kind[1] = (params->control[3] & LT_DI_GRID) ? 'D' : (params->control[3] & LT_RESERVOIR) ? 'R' :
		(params->control[3] & LT_FINAL) ? 'F' :
		(params->control[3] & LT_GRADIENT) ? 'G' : (params->control[3] & LT_EMITTER_VISIBILITY) ? 'V' : 'M';
	draw.kind[2] = (uint8_t)(rectangle[0] >= (int32_t)xgpu_vulkan_image_description(inputs)->width);
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
	xgpu_vulkan_lt_work_note(pass, rectangle, params->control);
}

/* whether image may be written by a raygen kernel */
static int lt_storage(struct xgpu_vulkan_image *image)
{
	return image && (xgpu_vulkan_image_description(image)->usage & XGPU_VULKAN_USAGE_STORAGE);
}

/* one of the unified light's reservoirs' draws over rectangle of into
(lt/di.glsl's LT_DI_RESERVOIR) launched as its raygen kernel (LT_DI_LAUNCH:
the same main, its reservoir stored), where the device runs it and it is
made; else (and until then) the draw as before. The same code is faster
launched than drawn on a 4090 (~/dev/rt2-nsight-findings.md, "the compiler
cliff"). One kernel a draw, not the shading and rays split (#1671): no
records between two kernels */
static void lt_reservoir_draw(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *uniforms, const struct lt_params *params,
	const struct xgpu_vulkan_pipeline_description *pass, VkShaderModule launch, struct xgpu_vulkan_image *inputs,
	struct xgpu_vulkan_image *history, struct xgpu_vulkan_image *previous, struct xgpu_vulkan_image *guides,
	struct xgpu_vulkan_image *reservoirs)
{
	if (launch && lt_storage(into) && rectangle[2] > rectangle[0] && rectangle[3] > rectangle[1] &&
		xgpu_vulkan_trace_ready(launch))
	{
		struct xgpu_vulkan_trace work;

		memset(&work, 0, sizeof(work));
		if (lt_pass_inputs(work.textures, &work.uniforms, uniforms, params, inputs, history, previous, guides,
			reservoirs))
		{
			work.raygen = launch;
			work.outputs[0] = into;
			work.origin[0] = rectangle[0];
			work.origin[1] = rectangle[1];
			work.width = (uint32_t)(rectangle[2] - rectangle[0]);
			work.height = (uint32_t)(rectangle[3] - rectangle[1]);
			if (xgpu_vulkan_trace(&work))
			{
				xgpu_vulkan_lt_work_launch(work.raygen, work.origin, work.width, work.height, params->control);
				return;
			}
		}
	}
	lt_pass_draw(into, rectangle, uniforms, params, pass, inputs, history, previous, guides, reservoirs);
}

/* the unified light's main draw over rectangle of into (lt/di.glsl's main;
with params' LT_GUIDES, the direct guide into direct and the materials'
three into materials) as its two raygen kernels, where the device runs them
(~/dev/rt2-3x-plan.md lever 6): the shading kernel (LT_DI_SHADE) does all
but its picks' shadow rays and writes each pick that has one as a record
(lt.di_records); the rays' kernel (LT_DI_TRACE) walks those and the suns'
and the sky's, and keeps the mean. The one draw held the light choice, the
reuse's targets and the ray walks at once, its registers full and its rays'
latency unhidden; split, each kernel holds a part. The same light as the
draw's, to float rounding (lt/di.glsl's di_wave_defer). FALSE where it does
not draw it (no raygen kernels; one not made yet: both made before either
draws; a draw this frame that is not the main one with reservoirs: the
re-shade, RIS without reservoirs; the materials' guides evaluated by the main
draw itself; an image without storage), and the caller draws it as before,
every output written again */
static int lt_di_wave(struct xgpu_vulkan_image *into, struct xgpu_vulkan_image *direct,
	struct xgpu_vulkan_image *const materials[3], const int32_t rectangle[4], const struct xgpu_world_ao_pass *pass,
	const struct lt_params *params, struct xgpu_vulkan_image *inputs, struct xgpu_vulkan_image *history,
	struct xgpu_vulkan_image *previous, struct xgpu_vulkan_image *guides, struct xgpu_vulkan_image *reservoirs)
{
	const struct xgpu_vulkan_image_description *size = xgpu_vulkan_image_description(inputs);
	int guided = (params->control[3] & LT_GUIDES) != 0, shade, trace, index;
	struct xgpu_vulkan_trace work;

	if (!lt.di_shade || !lt.di_trace || !reservoirs || (params->control[3] & (LT_GRADIENT | LT_DI_GRID)) ||
		!(params->di[0] & LT_DI_REUSE) || (guided && !(params->di[0] & LT_DI_MATERIALS_DRAWN)) ||
		rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return 0;
	/* (both asked, so that each is made) */
	shade = xgpu_vulkan_trace_ready(lt.di_shade);
	trace = xgpu_vulkan_trace_ready(lt.di_trace);
	if (!shade || !trace || !lt_storage(into))
		return 0;
	for (index = 0; guided && index < 4; index++)
		if (!lt_storage(index ? materials[index - 1] : direct))
			return 0;
	/* (a pixel's 9 texels, lt/di.glsl's di_wave_at: 3 windows wide, 3 high) */
	lt.di_records = lt_image_with(lt.di_records, XGPU_VULKAN_FORMAT_RGBA32_UINT, 3 * size->width, 3 * size->height,
		XGPU_VULKAN_USAGE_STORAGE);
	if (!lt.di_records)
		return 0;
	memset(&work, 0, sizeof(work));
	if (!lt_pass_inputs(work.textures, &work.uniforms, pass, params, inputs, history, previous, guides, reservoirs))
		return 0;
	work.origin[0] = rectangle[0];
	work.origin[1] = rectangle[1];
	work.width = (uint32_t)(rectangle[2] - rectangle[0]);
	work.height = (uint32_t)(rectangle[3] - rectangle[1]);
	/* (the shading: its records, and the materials' guides (zeros: the
	material pass's are the guides', xgpu_vulkan_lt_guides_get)) */
	work.raygen = lt.di_shade;
	for (index = 0; guided && index < 3; index++)
		work.outputs[index] = materials[index];
	work.records = lt.di_records;
	if (!xgpu_vulkan_trace(&work))
		return 0;
	xgpu_vulkan_lt_work_launch(work.raygen, work.origin, work.width, work.height, params->control);
	/* (the rays: the light and the direct guide; the records its texture 6,
	lt/e1.frag's wave_records) */
	work.raygen = lt.di_trace;
	work.records = NULL;
	work.outputs[0] = into;
	work.outputs[1] = guided ? direct : NULL;
	work.outputs[2] = NULL;
	work.textures[6].kind = XGPU_VULKAN_IMAGE_2D;
	work.textures[6].sampler = lt.sampler;
	work.textures[6].image = lt.di_records;
	if (!xgpu_vulkan_trace(&work))
		return 0;
	xgpu_vulkan_lt_work_launch(work.raygen, work.origin, work.width, work.height, params->control);
	return 1;
}

/* a half float's value (visibility shares: 0 to 1) */
static float lt_half(uint16_t h)
{
	int exponent = (h >> 10) & 31;
	float mantissa = (float)(h & 1023);

	if (h & 0x8000)
		return 0.0f;
	if (!exponent)
		return mantissa * (1.0f / 16777216.0f);
	if (exponent == 31)
		return 1.0f;
	return ldexpf(1.0f + mantissa / 1024.0f, exponent - 15);
}

/* once a set, with the ray-traced scene built: each cell's share of rays
from points of it to points of each of its groups that the structure lets
through (lt/e1.frag's EMITTER_VISIBILITY, a texel 4 groups), read back (the
draw waited for: once, at the level's start), the cells' chances scaled by
it, so a lamp behind a wall is seldom drawn for a room it does not light */
static void lt_emitter_visibility(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const struct lt_params *frame_params)
{
	int cells = lt.emitter_counts[0] * lt.emitter_counts[1] * lt.emitter_counts[2], cell;
	int32_t rectangle[4];
	struct lt_params params = *frame_params;
	uint16_t *halves = NULL;
	double mean = 0.0;
	long counted = 0;

	/* (the pass's kernel into a half-float target: the dump's pipeline) */
	if (!xgpu_vulkan_pipeline_ready(&lt.copy))
	{
		(void)xgpu_vulkan_pipeline_prepare(&lt.copy);
		return;
	}
	lt.emitter_seen = 1;
	if (cells <= 0 || cells > LT_EMITTER_CELLS_MAXIMUM)
		return;
	lt.emitter_visibility = lt_image(lt.emitter_visibility, XGPU_VULKAN_FORMAT_RGBA16F, LT_EMITTER_CELL_GROUPS / 4,
		(uint32_t)cells);
	if (!lt.emitter_visibility)
		return;
	memcpy(params.emitter_grid, lt.emitter_grid, sizeof(params.emitter_grid));
	memcpy(params.emitter_counts, lt.emitter_counts, sizeof(params.emitter_counts));
	memcpy(params.emitter_bases, lt.emitter_bases, sizeof(params.emitter_bases));
	params.control[3] = LT_EMITTER_VISIBILITY;
	rectangle[0] = rectangle[1] = 0;
	rectangle[2] = LT_EMITTER_CELL_GROUPS / 4;
	rectangle[3] = cells;
	lt_pass_draw(lt.emitter_visibility, rectangle, pass, &params, &lt.copy, inputs, lt.means[0], lt.previous,
		lt.guides, NULL);
	if (xgpu_vulkan_read_halves(lt.emitter_visibility, 0, &halves) != 1 || !halves)
		return;
	for (cell = 0; cell < cells; cell++)
	{
		float seen[LT_EMITTER_CELL_GROUPS];
		int slot;

		for (slot = 0; slot < LT_EMITTER_CELL_GROUPS; slot++)
		{
			seen[slot] = lt_half(halves[(size_t)cell * LT_EMITTER_CELL_GROUPS + (size_t)slot]);
			if (lt_emitter_cell_groups[cell][slot] >= 0)
			{
				mean += seen[slot];
				counted++;
			}
		}
		lt_emitter_cell_write(cell, &lt_emitter_texels[lt.emitter_bases[1] + cell * LT_EMITTER_CELL_TEXELS], seen);
	}
	free(halves);
	xgpu_vulkan_image_upload(lt.table, 0, 0, 0, LT_EMITTER_ROW + (uint32_t)(lt.emitter_bases[1] / LT_TABLE_TEXELS), 0,
		LT_TABLE_TEXELS, (uint32_t)(cells * LT_EMITTER_CELL_TEXELS / LT_TABLE_TEXELS), 1,
		lt_emitter_texels[lt.emitter_bases[1]], LT_TABLE_TEXELS * 16,
		(uint32_t)(cells * LT_EMITTER_CELL_TEXELS * 16));
	host_logf(HOST_LOG_INFO, "vulkan: light transport: the light sources' cells' visibility found (%d cells, mean "
		"share %.2f)", cells, counted ? mean / (double)counted : 0.0);
}

/* HALO_LT_E1_DUMP: the mean as half floats, written as its frame comes */
static void lt_dump_one(const int32_t rectangle[4], const struct xgpu_world_ao_pass *uniforms, struct lt_params *params,
	struct xgpu_vulkan_image *mean, struct xgpu_vulkan_image *inputs, int what, const char *suffix);

/* HALO_LT_E1_DUMP: the mean (the irradiance), the geometric and shaded
normals, the pixels the pre-pass drew */
static void lt_dump(const int32_t rectangle[4], const struct xgpu_world_ao_pass *uniforms, struct lt_params *params,
	struct xgpu_vulkan_image *mean, struct xgpu_vulkan_image *inputs)
{
	lt_dump_one(rectangle, uniforms, params, mean, inputs, 0, "");
	lt_dump_one(rectangle, uniforms, params, mean, inputs, LT_COPY_GEOMETRIC, "_normal_geometric");
	lt_dump_one(rectangle, uniforms, params, mean, inputs, LT_COPY_SHADED, "_normal_shaded");
	lt_dump_one(rectangle, uniforms, params, mean, inputs, LT_COPY_PRESENT, "_present");
	/* (HALO_LT_E1_DUMP_REACH=<hex id>: each pixel's distance to that
	light over its range, whether it faces it, its owner: the per-kind
	calibration's band) */
	if (getenv("HALO_LT_E1_DUMP_REACH"))
	{
		/* (the row whose light's id's low word is the hex given) */
		uint32_t id = (uint32_t)strtoul(getenv("HALO_LT_E1_DUMP_REACH"), NULL, 16);
		int row;

		params->lights[3] = 0;
		for (row = 0; row < LT_TABLE_ROWS; row++)
			if (lt.ids[lt.ids_current][row][1] && lt.ids[lt.ids_current][row][0] == id)
				params->lights[3] = row;
		lt_dump_one(rectangle, uniforms, params, mean, inputs, LT_COPY_REACH, "_reach");
	}
}

static void lt_dump_one(const int32_t rectangle[4], const struct xgpu_world_ao_pass *uniforms, struct lt_params *params,
	struct xgpu_vulkan_image *mean, struct xgpu_vulkan_image *inputs, int what, const char *suffix)
{
	const struct xgpu_vulkan_image_description *size = xgpu_vulkan_image_description(mean);
	const char *folder = getenv("HALO_LT_E1_DUMP_DIR");
	uint16_t *halves = NULL;
	uint32_t header[4];
	char path[1024];
	FILE *file;

	if (!xgpu_vulkan_pipeline_ready(&lt.copy))
	{
		(void)xgpu_vulkan_pipeline_prepare(&lt.copy);
		return;
	}
	lt.dump = lt_image(lt.dump, XGPU_VULKAN_FORMAT_RGBA16F, size->width, size->height);
	if (!lt.dump)
		return;
	params->control[3] = LT_COPY | what;
	lt_pass_draw(lt.dump, rectangle, uniforms, params, &lt.copy, inputs, mean, lt.previous, lt.guides, NULL);
	if (xgpu_vulkan_read_halves(lt.dump, 0, &halves) != 1 || !halves)
		return;
	snprintf(path, sizeof(path), "%s/lt_e1_%lu%s.rgba16f", folder && *folder ? folder : ".", lt.since_start, suffix);
	file = fopen(path, "wb");
	if (file)
	{
		memcpy(header, "LTE1", 4);
		header[1] = size->width;
		header[2] = size->height;
		header[3] = (uint32_t)lt.since_start;
		fwrite(header, sizeof(header), 1, file);
		fwrite(halves, (size_t)size->width * size->height * 8, 1, file);
		fclose(file);
		host_logf(HOST_LOG_INFO, "vulkan: light transport E1: frame %lu's mean written (%s)", lt.since_start, path);
	}
	free(halves);
}

/* whether this frame's light is dumped (HALO_LT_E1_DUMP's frames,
HALO_LT_E1_DUMP_EVERY: every so many frames too, a held frame's) */
static int lt_dumping(void)
{
	static long every = -1;

	if (every < 0)
		every = getenv("HALO_LT_E1_DUMP_EVERY") ? atol(getenv("HALO_LT_E1_DUMP_EVERY")) : 0;
	return (lt.since_start < LT_DUMPS && lt.dumps[lt.since_start]) || (every > 0 && !(lt.since_start % every));
}

void xgpu_vulkan_lt_reshade(struct xgpu_vulkan_image *into, const struct xgpu_world_ao_pass *previous_pass,
	struct xgpu_vulkan_image *previous_inputs, struct xgpu_vulkan_image *previous_guides)
{
	const struct xgpu_vulkan_image_description *size;
	int32_t rectangle[4];
	int axis;

	if (!into || !previous_pass || !previous_inputs || !lt.made || !xgpu_vulkan_pipeline_ready(&lt.pass))
		return;
	size = xgpu_vulkan_image_description(previous_inputs);
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);
		int32_t low = previous_pass->corners[axis] < 0 ? 0 : previous_pass->corners[axis] > extent ? extent :
			previous_pass->corners[axis];
		int32_t high = previous_pass->corners[axis + 2] < low ? low : previous_pass->corners[axis + 2] > extent ?
			extent : previous_pass->corners[axis + 2];

		/* (a texel a 3x3 stratum) */
		rectangle[axis] = low / 3;
		rectangle[axis + 2] = (high + 2) / 3;
	}
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return;
	/* (the unified light's kernel where the frame before drew with it: its
	list's parity and grid, that frame's, still in the table) */
	if ((lt.reshade_params.di[0] & LT_DI_ON) && !xgpu_vulkan_pipeline_ready(&lt.di_pass))
		return;
	lt_pass_draw(into, rectangle, previous_pass, &lt.reshade_params, (lt.reshade_params.di[0] & LT_DI_ON) ? &lt.di_pass :
		&lt.pass, previous_inputs, lt.means[lt.current], previous_inputs, previous_guides,
		(lt.reshade_params.di[0] & LT_DI_KEPT) ? lt.reservoirs[lt.di_reshade_reservoir] : NULL);
}

/* ---------- the unified direct light (the default; HALO_LT_DI=old off; lt/di.glsl, its
layout and estimator; ~/dev/rt2-unified-design.md section 2A, plan step 5).
ONE list: every light a record of LT_TABLE_TEXELS texels in the table's
columns from LT_DI_COLUMN (the level's light sources' triangles once a set;
the frame's suns, dynamic lights, flashlight and object lamps each frame, at
the frame's parity's rows, so that the denoiser's re-shade, which draws with
the frame before's uniforms, finds that frame's list as it was). Groups for
drawing candidates: the level's light sources' groups, each dynamic light
alone, each object's lamps together. ONE grid, drawn by the GPU each frame
from the groups (lt/di.glsl's DI_GRID) and copied into the table's columns
from LT_DI_GRID_COLUMN. Each dynamic light has a stable key (its id, or its
lamp's owner and index in the world): each row of the frame before is told
its row now (texel 7, -1 none), by which the reservoirs keep their light. */
#define LT_DI_COLUMN 8
#define LT_DI_GRID_COLUMN 16
#define LT_DI_DYNAMIC_ROW 8192
#define LT_DI_DYNAMIC_LIGHTS 1024
/* the frame's groups at its parity's rows: the level's (their ids steady
from frame to frame), then the dynamic lights' */
#define LT_DI_STATIC_GROUPS 1024
#define LT_DI_GROUP_ROW 10240
#define LT_DI_DYNAMIC_GROUPS 512
#define LT_DI_GROUPS (LT_DI_STATIC_GROUPS + LT_DI_DYNAMIC_GROUPS)
#define LT_DI_CELLS 8192
#define LT_DI_CELL_TEXELS 8
/* the share of candidates drawn by the classes' power, not the cell's */
#define LT_DI_GLOBAL 0.1f
/* the grid: over the level's light sources and LT_DI_MARGIN past them, its
cells as small as LT_DI_CELLS of them let them be, no less than
LT_DI_CELL_LEAST (without light sources: LT_DI_REACH about the camera,
snapped to LT_DI_SNAP so that it seldom moves) */
#define LT_DI_MARGIN 24.0f
#define LT_DI_CELL_LEAST 2.0f
#define LT_DI_REACH 256.0f
#define LT_DI_SNAP 128.0f
#define LT_DI_KIND_TRIANGLE 4
#define LT_DI_KIND_ENV 5
_Static_assert(LT_DI_GRID_COLUMN + LT_DI_CELL_TEXELS <= LT_TABLE_WIDTH && LT_DI_COLUMN + LT_TABLE_TEXELS <=
	LT_DI_GRID_COLUMN && 2 * LT_DI_CELLS <= LT_TABLE_HEIGHT, "the unified list's and grid's columns");
_Static_assert(XGPU_VULKAN_LT_EMITTERS_MAXIMUM <= LT_DI_DYNAMIC_ROW && LT_DI_DYNAMIC_ROW + 2 * LT_DI_DYNAMIC_LIGHTS <=
	LT_DI_GROUP_ROW && LT_EMITTER_GROUPS_MAXIMUM <= LT_DI_STATIC_GROUPS && LT_DI_GROUP_ROW + 2 * LT_DI_GROUPS <=
	LT_TABLE_HEIGHT, "lt/di.glsl's rows");
_Static_assert(LT_DI_GROUP_ROW == 10240 && LT_DI_GROUPS == 1536, "lt/di.glsl's DI_GROUP_ROW and DI_GROUPS");

static struct
{
	/* the frame's dynamic records and groups, and the level's (once a set) */
	float rows[LT_DI_DYNAMIC_LIGHTS][LT_TABLE_TEXELS][4];
	float groups[LT_DI_GROUPS][LT_TABLE_TEXELS][4];
	float statics[XGPU_VULKAN_LT_EMITTERS_MAXIMUM][LT_TABLE_TEXELS][4];
	float static_groups[LT_DI_STATIC_GROUPS][LT_TABLE_TEXELS][4];
	/* each parity's dynamic rows' keys and count (the frame before's: the
	other parity's) */
	uint64_t keys[2][LT_DI_DYNAMIC_LIGHTS];
	/* (and their texel 7's z: placed on the first-person weapon, kept for
	the frame before's rows' texel 7, written again with their row now) */
	float view_model[2][LT_DI_DYNAMIC_LIGHTS];
	int counts[2], parity, had;
	/* the level's set in the table (lt.emitter_version's; 0 none), its
	groups and power; whether it changed this frame */
	int static_version, static_group_count, static_changed;
	float static_power;
	/* the level's light sources' box; the grid (its low corner, cell,
	cells), whether it moved this frame */
	float static_low[3], static_high[3];
	float grid_low[3], grid_size;
	int grid_dims[3];
} lt_di;
/* (the re-shade's frame before: lt_di_reshade) */
static int lt_di_before_valid;

/* the grid's box: over the level's light sources, else about the camera;
whether it is not the frame before's */
static int lt_di_grid(const float eye[3], int emitters)
{
	float low[3], high[3], size;
	int axis, dims[3], moved = 0;

	for (axis = 0; axis < 3; axis++)
	{
		if (emitters)
		{
			low[axis] = lt_di.static_low[axis] - LT_DI_MARGIN;
			high[axis] = lt_di.static_high[axis] + LT_DI_MARGIN;
		}
		else
		{
			low[axis] = floorf((eye[axis] - LT_DI_REACH) / LT_DI_SNAP) * LT_DI_SNAP;
			high[axis] = low[axis] + 2.0f * LT_DI_REACH + LT_DI_SNAP;
		}
	}
	for (size = LT_DI_CELL_LEAST;; size *= 1.125f)
	{
		long all = 1;

		for (axis = 0; axis < 3; axis++)
		{
			dims[axis] = (int)ceilf((high[axis] - low[axis]) / size);
			dims[axis] = dims[axis] < 1 ? 1 : dims[axis];
			all *= dims[axis];
		}
		if (all <= LT_DI_CELLS)
			break;
	}
	for (axis = 0; axis < 3; axis++)
	{
		moved |= low[axis] != lt_di.grid_low[axis] || dims[axis] != lt_di.grid_dims[axis];
		lt_di.grid_low[axis] = low[axis];
		lt_di.grid_dims[axis] = dims[axis];
	}
	moved |= size != lt_di.grid_size;
	lt_di.grid_size = size;
	return moved;
}

/* as at the start (a restart, a checkpoint put back): no frame before, the
level's set uploaded again */
static void lt_di_reset(void)
{
	lt_di.counts[0] = lt_di.counts[1] = 0;
	lt_di.had = 0;
	lt_di.parity = 0;
	lt_di.static_version = 0;
	lt_di.static_group_count = 0;
	lt_di.static_power = 0.0f;
	lt_di.grid_size = 0.0f;
	lt_di_before_valid = 0;
	lt.di_reservoirs_valid = 0;
	lt.di_reshade_reservoir = -1;
}

static float lt_di_luminance(const float *c)
{
	return 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
}

/* a group's record: first row, count, intensity; its box and flat axis
(NULL none), 1 / its range; its class's cumulative and own shares later */
static void lt_di_group(float (*g)[4], int first, int count, float intensity, const float low[3], const float high[3],
	const float *axis, float inverse_range)
{
	memset(g, 0, sizeof(float) * LT_TABLE_TEXELS * 4);
	lt_set(g[0], (float)first, (float)count, intensity, 0.0f);
	lt_set(g[1], low[0], low[1], low[2], axis ? 1.0f : 0.0f);
	lt_set(g[2], high[0], high[1], high[2], inverse_range);
	lt_set(g[3], axis ? axis[0] : 0.0f, axis ? axis[1] : 0.0f, axis ? axis[2] : 1.0f, 0.0f);
}

/* the most weights an alias table is made over: a group's triangles (the
level's light sources' every triangle at most) or a kind's groups */
#define LT_DI_ALIAS_MOST (XGPU_VULKAN_LT_EMITTERS_MAXIMUM > LT_DI_GROUPS ? XGPU_VULKAN_LT_EMITTERS_MAXIMUM : LT_DI_GROUPS)
_Static_assert(LT_DI_DYNAMIC_LIGHTS <= LT_DI_ALIAS_MOST, "a frame's object lamps' group within an alias table's most");

/* an alias table over count weights (Walker 1977; Vose 1991's two
worklists, in doubles): entry i keeps itself where a uniform number in
[0, 1) is below threshold[i], else its alias[i], so that lt/di.glsl draws
one in O(1) (di_global_pick, di_light_pick: one entry's read, not a search
of the shares' sums), each with its weight's share of the total exactly
(the shares the draws divide by: written from the same doubles). A total
of 0 keeps every entry itself (each its 1 / count) */
static void lt_di_alias(const float *weight, int count, double total, float *threshold, int stride, int *alias)
{
	static double scaled[LT_DI_ALIAS_MOST];
	static int small[LT_DI_ALIAS_MOST], large[LT_DI_ALIAS_MOST];
	int index, smalls = 0, larges = 0;

	for (index = 0; index < count; index++)
	{
		scaled[index] = total > 0.0 ? (double)weight[index] * (double)count / total : 1.0;
		alias[index] = index;
		if (scaled[index] < 1.0)
			small[smalls++] = index;
		else
			large[larges++] = index;
	}
	while (smalls > 0 && larges > 0)
	{
		int less = small[--smalls], more = large[larges - 1];

		threshold[less * stride] = (float)scaled[less];
		alias[less] = more;
		scaled[more] -= 1.0 - scaled[less];
		if (scaled[more] < 1.0)
		{
			larges--;
			small[smalls++] = more;
		}
	}
	/* (what is left is a whole bucket each, but for the doubles'
	rounding) */
	while (larges > 0)
		threshold[large[--larges] * stride] = 1.0f;
	while (smalls > 0)
		threshold[small[--smalls] * stride] = 1.0f;
}

/* the groups' global shares (texel 0's w up to and with each, 3's w its
own) and their alias table (texel 4: x the threshold, y the alias, of
these groups): their importance to the view, intensity over the distance
squared from the eye to the group's box, no nearer than its own size (the
old object lamps' sampler's distribution: a small lamp by the player,
which lights the ground about the player, is drawn as often as its light
there asks, though a cell's weights, at its size, cannot see it); their
sum */
static float lt_di_shares(float (*groups)[LT_TABLE_TEXELS][4], int count, const float eye[3])
{
	static float importance[LT_DI_GROUPS];
	static int alias[LT_DI_GROUPS];
	double total = 0.0, running = 0.0;
	int index, axis;

	for (index = 0; index < count; index++)
	{
		float d2 = 0.0f, size2 = 0.0f;

		for (axis = 0; axis < 3; axis++)
		{
			float low = groups[index][1][axis], high = groups[index][2][axis];
			float out = eye[axis] < low ? low - eye[axis] : eye[axis] > high ? eye[axis] - high : 0.0f;

			d2 += out * out;
			size2 += 0.25f * (high - low) * (high - low);
		}
		size2 = size2 > 0.01f ? size2 : 0.01f;
		importance[index] = groups[index][0][2] > 0.0f ? groups[index][0][2] / (d2 > size2 ? d2 : size2) : 0.0f;
		if (!isfinite(importance[index]))
			importance[index] = 0.0f;
		total += importance[index];
	}
	for (index = 0; index < count; index++)
	{
		running += importance[index];
		groups[index][0][3] = total > 0.0 ? (index == count - 1 ? 1.0f : (float)(running / total)) : 0.0f;
		groups[index][3][3] = total > 0.0 ? (float)(importance[index] / total) : 0.0f;
	}
	if (count > 0)
	{
		lt_di_alias(importance, count, total, &groups[0][4][0], LT_TABLE_TEXELS * 4, alias);
		for (index = 0; index < count; index++)
			groups[index][4][1] = (float)alias[index];
	}
	return (float)total;
}

/* a triangle's record: corner and edges, area, flags (-1 a world
emitter's; else owner x 4 + additive x 2 + two-sided), radiance; its
share of its group set by the caller */
static float lt_di_triangle(float (*t)[4], const float corners[9], const float radiance[3], float flags)
{
	float e1[3], e2[3], normal[3], area;
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		e1[axis] = corners[3 + axis] - corners[axis];
		e2[axis] = corners[6 + axis] - corners[axis];
	}
	lt_emitter_cross(e1, e2, normal);
	area = 0.5f * sqrtf(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
	memset(t, 0, sizeof(float) * LT_TABLE_TEXELS * 4);
	lt_set(t[0], corners[0], corners[1], corners[2], 0.0f);
	lt_set(t[1], e1[0], e1[1], e1[2], area);
	lt_set(t[2], e2[0], e2[1], e2[2], flags);
	lt_set(t[3], radiance[0], radiance[1], radiance[2], 0.0f);
	lt_set(t[4], 0.0f, 0.0f, 0.0f, (float)LT_DI_KIND_TRIANGLE);
	lt_set(t[7], -1.0f, 0.0f, 0.0f, 0.0f);
	/* (its intensity: L A / pi, both sides' where it glows toward both) */
	return lt_di_luminance(radiance) * area / 3.14159265f * (flags >= 0.0f && fmodf(flags, 2.0f) > 0.5f ? 2.0f : 1.0f);
}

/* a group's triangles' shares (rows first to first + count, intensity
each): texel 3's w up to and with each, 4's x its own; and their alias
table (texel 4: y the threshold, z the alias, of the group's rows) */
static void lt_di_triangle_shares(float (*rows)[LT_TABLE_TEXELS][4], const float *intensity, int count)
{
	static int alias[LT_DI_ALIAS_MOST];
	double total = 0.0, running = 0.0;
	int index;

	/* (count at most a group's: the level's light sources' or a frame's
	dynamic rows, both within LT_DI_ALIAS_MOST) */
	if (count <= 0)
		return;
	for (index = 0; index < count; index++)
		total += intensity[index];
	for (index = 0; index < count; index++)
	{
		running += intensity[index];
		rows[index][3][3] = total > 0.0 ? (index == count - 1 ? 1.0f : (float)(running / total)) : 1.0f;
		rows[index][4][0] = total > 0.0 ? (float)(intensity[index] / total) : 1.0f / (float)count;
	}
	lt_di_alias(intensity, count, total, &rows[0][4][1], LT_TABLE_TEXELS * 4, alias);
	for (index = 0; index < count; index++)
		rows[index][4][2] = (float)alias[index];
}

static void lt_di_box_add(float low[3], float high[3], const float *p)
{
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		low[axis] = p[axis] < low[axis] ? p[axis] : low[axis];
		high[axis] = p[axis] > high[axis] ? p[axis] : high[axis];
	}
}

/* the level's light sources as the list's first rows and groups, once a set */
static void lt_di_statics(void)
{
	const struct xgpu_vulkan_lt_emitter *set;
	static float intensity[XGPU_VULKAN_LT_EMITTERS_MAXIMUM];
	int count, groups, solved, version, triangle, group;

	lt_di.static_changed = 0;
	if (!lt.table)
		return;
	set = xgpu_vulkan_lt_emitters(&count, &groups, &solved, &version);
	if (!set || count <= 0 || groups <= 0 || groups > LT_DI_STATIC_GROUPS || count > XGPU_VULKAN_LT_EMITTERS_MAXIMUM)
		version = -1;
	if (version == lt_di.static_version)
		return;
	lt_di.static_version = version;
	lt_di.static_changed = 1;
	lt_di.static_group_count = 0;
	lt_di.static_power = 0.0f;
	if (version < 0)
		return;
	for (triangle = 0; triangle < count; triangle++)
		intensity[triangle] = lt_di_triangle(lt_di.statics[triangle], set[triangle].corners, set[triangle].radiance,
			-1.0f);
	/* (the triangles in their groups' order, as the game sends them) */
	for (group = 0; group < groups; group++)
		lt_di_group(lt_di.static_groups[group], 0, 0, 0.0f, (const float[3]){ 0.0f, 0.0f, 0.0f },
			(const float[3]){ 0.0f, 0.0f, 0.0f }, NULL, 0.0f);
	for (triangle = 0; triangle < count;)
	{
		int first = triangle, axis, corner, in = set[triangle].group;
		float low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f };
		float normal[3] = { 0.0f, 0.0f, 0.0f }, area = 0.0f, power = 0.0f, length;

		while (triangle < count && set[triangle].group == in)
		{
			float n[3];

			lt_emitter_cross(lt_di.statics[triangle][1], lt_di.statics[triangle][2], n);
			for (axis = 0; axis < 3; axis++)
				normal[axis] += n[axis];
			area += lt_di.statics[triangle][1][3];
			power += intensity[triangle];
			for (corner = 0; corner < 3; corner++)
				lt_di_box_add(low, high, set[triangle].corners + 3 * corner);
			triangle++;
		}
		if (in < 0 || in >= groups)
			continue;
		lt_di_triangle_shares(lt_di.statics + first, intensity + first, triangle - first);
		length = sqrtf(normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2]);
		for (axis = 0; axis < 3 && length > 0.0f; axis++)
			normal[axis] /= length;
		/* (flat: the summed normal nearly as long as twice the area, as
		lt_emitter_tables has it) */
		lt_di_group(lt_di.static_groups[in], first, triangle - first, power, low, high,
			length >= 0.95f * 2.0f * area ? normal : NULL, 0.0f);
	}
	lt_di.static_group_count = groups;
	lt_di.static_power = 0.0f;
	for (group = 0; group < groups; group++)
		lt_di.static_power += lt_di.static_groups[group][0][2];
	for (group = 0; group < 3; group++)
	{
		lt_di.static_low[group] = 1.0e30f;
		lt_di.static_high[group] = -1.0e30f;
	}
	for (group = 0; group < groups; group++)
		if (lt_di.static_groups[group][0][2] > 0.0f)
		{
			lt_di_box_add(lt_di.static_low, lt_di.static_high, lt_di.static_groups[group][1]);
			lt_di_box_add(lt_di.static_low, lt_di.static_high, lt_di.static_groups[group][2]);
		}
	xgpu_vulkan_image_upload(lt.table, 0, 0, LT_DI_COLUMN, 0, 0, LT_TABLE_TEXELS, (uint32_t)count, 1, lt_di.statics,
		LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * (uint32_t)count * 16);
	host_logf(HOST_LOG_INFO, "vulkan: light transport: the unified list's level lights: %d triangles, %d groups "
		"(intensity %.3g)", count, groups, (double)lt_di.static_power);
}

/* (keys: a light's kind of key in the top byte) */
#define LT_DI_KEY_ROW (2ull << 56)
#define LT_DI_KEY_LIGHT (1ull << 56)
#define LT_DI_KEY_FLASHLIGHT (4ull << 56)
#define LT_DI_KEY_LAMP (5ull << 56)

/* a disk light's group (a point, a spot, a panel: its row's texels) */
static void lt_di_disk_group(float (*g)[4], int row, const float (*t)[4])
{
	float r = t[0][3] > 0.0f ? t[0][3] : 0.0f, low[3], high[3];
	float intensity = lt_di_luminance(t[4]) * ((int)t[4][3] == LT_KIND_PANEL ? r * r : 1.0f);
	int axis;

	for (axis = 0; axis < 3; axis++)
	{
		low[axis] = t[0][axis] - r;
		high[axis] = t[0][axis] + r;
	}
	lt_di_group(g, row, 1, intensity > 0.0f ? intensity : 0.0f, low, high, NULL, t[1][3] > 0.0f ? t[1][3] : 0.0f);
}

static uint32_t lt_di_lamp_owner;
static const struct xgpu_vulkan_lt_object_lamp *lt_di_lamps_sorting;

static int lt_di_lamp_order(const void *a, const void *b)
{
	const struct xgpu_vulkan_lt_object_lamp *x = &lt_di_lamps_sorting[*(const int *)a];
	const struct xgpu_vulkan_lt_object_lamp *y = &lt_di_lamps_sorting[*(const int *)b];

	if (x->owner != y->owner)
		return x->owner < y->owner ? -1 : 1;
	return x->id < y->id ? -1 : x->id > y->id ? 1 : 0;
}

/* the re-shade's unified light: the frame before's (its params' di
fields, kept here), this frame's kept for the next; none the frame before:
this frame's */
static struct lt_params lt_di_before;

static void lt_di_reshade(struct lt_params *reshade, const struct lt_params *now)
{
	if ((now->di[0] & LT_DI_ON) && lt_di_before_valid)
	{
		memcpy(reshade->di, lt_di_before.di, sizeof(reshade->di));
		reshade->di[0] &= ~LT_DI_REUSE;
		memcpy(reshade->di_counts, lt_di_before.di_counts, sizeof(reshade->di_counts));
		memcpy(reshade->di_grid, lt_di_before.di_grid, sizeof(reshade->di_grid));
		memcpy(reshade->di_power, lt_di_before.di_power, sizeof(reshade->di_power));
		memcpy(reshade->di_dims, lt_di_before.di_dims, sizeof(reshade->di_dims));
		reshade->di_before_grid = lt_di_before.di_before_grid;
	}
	lt_di_before = *now;
	lt_di_before_valid = (now->di[0] & LT_DI_ON) != 0;
}

/* the frame's list, groups and grid (after lt_table, before the draws):
params' di fields; 0 where it cannot be drawn this frame */
static int lt_di_frame(struct lt_params *params, int light, const struct xgpu_world_ao_pass *pass,
	struct xgpu_vulkan_image *inputs)
{
	int parity, before, base, group_base, count = 0, groups = 0, row, index, statics, most, block_rows = 0;
	int emitters;
	uint64_t *keys;
	float importance, dynamic_importance;
	int32_t rectangle[4];

	if (!lt.table || !xgpu_vulkan_pipeline_ready(&lt.di_pass) || !xgpu_vulkan_pipeline_ready(&lt.di_reservoir_pass))
		return 0;
	lt_di_statics();
	parity = lt_di.parity ^= 1;
	before = parity ^ 1;
	base = LT_DI_DYNAMIC_ROW + parity * LT_DI_DYNAMIC_LIGHTS;
	group_base = LT_DI_GROUP_ROW + parity * LT_DI_GROUPS;
	keys = lt_di.keys[parity];
	/* (the level's groups first, where the level's light sources are lit) */
	emitters = params->emitter_counts[3] > 0 && lt_di.static_group_count > 0;
	statics = emitters ? lt_di.static_group_count : 0;
	if (statics > 0)
		memcpy(lt_di.groups, lt_di.static_groups, sizeof(lt_di.groups[0]) * (size_t)statics);
	groups = statics;
	most = statics + LT_DI_DYNAMIC_GROUPS;
	/* (no suns: they keep their own estimator, lt/e1.frag's sun_real, in
	the main draw; a sun is one known, dominant light, not one of many) */
	/* (the dynamic lights: the block's rows the pass lights, row r's group
	the dynamic groups' r-th, an empty one where the pass does not light the
	row, so that lt/di.glsl finds a row of the game's dynamic-lights grid's
	cell (cell_lights) by its group; block_rows of them) */
	for (row = 0; row < params->lights[0] && row < XGPU_DYNAMIC_LIGHTS_MAXIMUM && count < LT_DI_DYNAMIC_LIGHTS &&
		groups < most; row++)
	{
		const float (*t)[4] = lt.texels[row];
		const uint32_t *id = lt.ids[lt.ids_current][row];

		block_rows = row + 1;
		if (t[4][3] < 0.0f || t[4][3] > 2.5f)
		{
			static const float none[3] = { 0.0f, 0.0f, 0.0f };

			lt_di_group(lt_di.groups[groups++], base, 0, 0.0f, none, none, NULL, 0.0f);
			continue;
		}
		memcpy(lt_di.rows[count], t, sizeof(lt_di.rows[count]));
		/* (texel 7's z: 1 where the game placed the light on the
		first-person weapon, lt/di.glsl's di_holders; its w the instance
		of the object it is on, lt/e1.frag's light_carrier) */
		lt_set(lt_di.rows[count][7], -1.0f, 0.0f, lt.first_person[row] ? 1.0f : 0.0f, t[7][3]);
		keys[count] = id[1] ? LT_DI_KEY_LIGHT | ((uint64_t)(id[1] & 0xffffffu) << 32) | id[0] : LT_DI_KEY_ROW |
			(uint64_t)row;
		lt_di_disk_group(lt_di.groups[groups++], base + count, t);
		count++;
	}
	/* (the view's shadowed flashlight: its own row, a spot with the gel) */
	if (light && (params->lights[2] & LT_LIGHTS_FLASHLIGHT) && (int)lt.texels[LT_FLASHLIGHT_ROW][4][3] == LT_KIND_SPOT &&
		count < LT_DI_DYNAMIC_LIGHTS && groups < most)
	{
		memcpy(lt_di.rows[count], lt.texels[LT_FLASHLIGHT_ROW], sizeof(lt_di.rows[count]));
		lt_set(lt_di.rows[count][7], -1.0f, 0.0f, 0.0f, 0.0f);
		keys[count] = LT_DI_KEY_FLASHLIGHT;
		lt_di_disk_group(lt_di.groups[groups++], base + count, (const float (*)[4])lt_di.rows[count]);
		count++;
	}
	/* (the objects' lamps, a level lit live: each object's together) */
	if (params->emitter_bases[3] > 0)
	{
		static int order[XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM];
		static float intensity[XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM];
		int lamps, at, window_now = xgpu_vulkan_lt_lights_window() & 3;
		const struct xgpu_vulkan_lt_object_lamp *list = xgpu_vulkan_lt_object_lamps(xgpu_vulkan_lt_lights_window(),
			&lamps);

		if (lamps > params->emitter_bases[3])
			lamps = params->emitter_bases[3];
		if (lamps > XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM)
			lamps = XGPU_VULKAN_LT_OBJECT_LAMPS_MAXIMUM;
		for (index = 0; list && index < lamps; index++)
			order[index] = index;
		lt_di_lamps_sorting = list;
		if (list && lamps > 1)
			qsort(order, (size_t)lamps, sizeof(order[0]), lt_di_lamp_order);
		for (at = 0; list && at < lamps && groups < most;)
		{
			int first = count, corner;
			float low[3] = { 1.0e30f, 1.0e30f, 1.0e30f }, high[3] = { -1.0e30f, -1.0e30f, -1.0e30f }, power = 0.0f;

			lt_di_lamp_owner = list[order[at]].owner;
			while (at < lamps && list[order[at]].owner == lt_di_lamp_owner && count < LT_DI_DYNAMIC_LIGHTS)
			{
				const struct xgpu_vulkan_lt_object_lamp *lamp = &list[order[at++]];
				float flags = (float)(lamp->owner & 0xFFFFFu) * 4.0f + (lamp->additive ? 2.0f : 0.0f) +
					(lamp->two_sided ? 1.0f : 0.0f);

				intensity[count - first] = lt_di_triangle(lt_di.rows[count], lamp->corners, lamp->radiance, flags);
				if (!(intensity[count - first] > 0.0f) || !isfinite(intensity[count - first]))
					intensity[count - first] = 0.0f;
				power += intensity[count - first];
				for (corner = 0; corner < 3; corner++)
					lt_di_box_add(low, high, lamp->corners + 3 * corner);
				keys[count++] = LT_DI_KEY_LAMP | (order[at - 1] < lt_lamp_key_count[window_now] ?
					lt_lamp_keys[window_now][order[at - 1]] : 0xffffffffu - (uint32_t)order[at - 1]);
			}
			if (count == first)
				break;
			lt_di_triangle_shares(lt_di.rows + first, intensity, count - first);
			lt_di_group(lt_di.groups[groups++], base + first, count - first, power, low, high, NULL, 0.0f);
		}
	}
	/* (each kind its own shares: the level's light sources' and the
	dynamic lights', each drawn by candidates of its own, lt/di.glsl) */
	importance = lt_di_shares(lt_di.groups, statics, pass->camera[0]);
	dynamic_importance = lt_di_shares(lt_di.groups + statics, groups - statics, pass->camera[0]);
	/* (each row's row the frame before, texel 7's y, by its key: the
	temporal merge's MIS weighs a sample by its light there too) */
	lt_di_hash(lt_di.keys[before], lt_di.had ? lt_di.counts[before] : 0);
	for (index = 0; index < count; index++)
	{
		int found = lt_di_find(keys[index]);

		lt_di.rows[index][7][1] = found >= 0 ? (float)(LT_DI_DYNAMIC_ROW + before * LT_DI_DYNAMIC_LIGHTS + found) : -1.0f;
		lt_di.view_model[parity][index] = lt_di.rows[index][7][2];
	}
	lt_di.counts[parity] = count;
	if (count > 0)
		xgpu_vulkan_image_upload(lt.table, 0, 0, LT_DI_COLUMN, (uint32_t)base, 0, LT_TABLE_TEXELS, (uint32_t)count, 1,
			lt_di.rows, LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * (uint32_t)count * 16);
	if (groups > 0)
		xgpu_vulkan_image_upload(lt.table, 0, 0, LT_DI_COLUMN, (uint32_t)group_base, 0, LT_TABLE_TEXELS,
			(uint32_t)groups, 1, lt_di.groups, LT_TABLE_TEXELS * 16, LT_TABLE_TEXELS * (uint32_t)groups * 16);
	/* (the frame before's rows told their row now, by their keys; their
	texel 7's z kept, which the denoiser's re-shade reads on them: a light
	the game placed on the first-person weapon lights it there too,
	lt/di.glsl's di_holders. Written 0, the re-shade left the weapon's own
	lights out of its pixels and saw their light go every frame) */
	if (lt_di.had && lt_di.counts[before] > 0)
	{
		static float now[LT_DI_DYNAMIC_LIGHTS][4];
		int before_count = lt_di.counts[before];

		lt_di_hash(keys, count);
		for (index = 0; index < before_count; index++)
		{
			int found = lt_di_find(lt_di.keys[before][index]);

			lt_set(now[index], found >= 0 ? (float)(base + found) : -1.0f, -1.0f, lt_di.view_model[before][index],
				0.0f);
		}
		xgpu_vulkan_image_upload(lt.table, 0, 0, LT_DI_COLUMN + 7, (uint32_t)(LT_DI_DYNAMIC_ROW + before *
			LT_DI_DYNAMIC_LIGHTS), 0, 1, (uint32_t)before_count, 1, now, 16, 16 * (uint32_t)before_count);
	}
	{
		int moved = lt_di_grid(pass->camera[0], emitters);

		params->di[0] = LT_DI_ON | (emitters ? LT_DI_EMITTERS : 0) |
			(moved || !lt_di.had || lt_di.static_changed ? LT_DI_GRID_FRESH : 0);
	}
	lt_di.had = 1;
	params->di[1] = base;
	params->di[2] = group_base;
	params->di[3] = parity * LT_DI_CELLS;
	params->di_counts[0] = 0;
	params->di_counts[1] = count;
	params->di_counts[2] = statics;
	params->di_counts[3] = groups;
	lt_set(params->di_grid, lt_di.grid_low[0], lt_di.grid_low[1], lt_di.grid_low[2], 1.0f / lt_di.grid_size);
	params->di_dims[0] = lt_di.grid_dims[0];
	params->di_dims[1] = lt_di.grid_dims[1];
	params->di_dims[2] = lt_di.grid_dims[2];
	params->di_dims[3] = lt_di.grid_dims[0] * lt_di.grid_dims[1] * lt_di.grid_dims[2];
	params->di_before_grid = before * LT_DI_CELLS;
	lt_set(params->di_power, importance, dynamic_importance, LT_DI_GLOBAL, (float)block_rows);
	/* (the grid: drawn, then copied into the table at the parity's rows) */
	lt.di_grid_image = lt_image(lt.di_grid_image, XGPU_VULKAN_FORMAT_RGBA32F, LT_TABLE_WIDTH, LT_TABLE_HEIGHT);
	if (!lt.di_grid_image)
		return 0;
	{
		struct lt_params grid_params = *params;

		grid_params.control[3] = LT_DI_GRID;
		rectangle[0] = LT_DI_GRID_COLUMN;
		rectangle[1] = parity * LT_DI_CELLS;
		rectangle[2] = LT_DI_GRID_COLUMN + LT_DI_CELL_TEXELS;
		rectangle[3] = (parity + 1) * LT_DI_CELLS;
		lt_pass_draw(lt.di_grid_image, rectangle, pass, &grid_params, &lt.di_pass, inputs, lt.means[0], lt.previous,
			lt.guides, NULL);
		xgpu_vulkan_image_copy_rectangle(lt.di_grid_image, 0, lt.table, rectangle);
	}
	return 1;
}

/* ---------- the denoisers' guides (xgpu_vulkan_lt.h) */

int xgpu_vulkan_lt_guides_on(void)
{
	lt_settings();
	return lt.guides_on && xgpu_vulkan_lt_mode();
}

/* the surfaces' materials as the material pass drew them (diffuse albedo,
specular albedo, emission: lt/material_draw.frag), where it did at the
lighting's size (width x height): the raster's, exact at edges and in its
texture footprints; at a reduced lighting resolution their point copies at
its pixels (lt_scaled). 0 where the main draw's primary rays evaluate them
instead (no material pass this frame, another size, or
HALO_LT_MATERIAL_RAYS=1, checking): the design's M1a and M1b,
~/dev/rt2-material-pass.md */
static int lt_raster_materials(uint32_t width, uint32_t height, struct xgpu_vulkan_image *raster[3])
{
	raster[0] = raster[1] = raster[2] = NULL;
	if (lt.material_rays)
		return 0;
	if (lt.low_materials_valid && lt.low_materials[0] &&
		xgpu_vulkan_image_description(lt.low_materials[0])->width == width &&
		xgpu_vulkan_image_description(lt.low_materials[0])->height == height)
	{
		raster[0] = lt.low_materials[0];
		raster[1] = lt.low_materials[1];
		raster[2] = lt.low_materials[2];
		return 1;
	}
	if (!xgpu_vulkan_stream_material_targets(raster) ||
		xgpu_vulkan_image_description(raster[0])->width != width ||
		xgpu_vulkan_image_description(raster[0])->height != height)
	{
		raster[0] = raster[1] = raster[2] = NULL;
		return 0;
	}
	return 1;
}

void xgpu_vulkan_lt_guides_get(struct xgpu_vulkan_lt_guides *out)
{
	struct xgpu_vulkan_image *indirect[XGPU_VULKAN_LT_INDIRECT_GUIDES];
	uint32_t indirect_valid = 0;
	static const int indirect_kinds[XGPU_VULKAN_LT_INDIRECT_GUIDES] = { XGPU_VULKAN_LT_GUIDE_INDIRECT_DIFFUSE,
		XGPU_VULKAN_LT_GUIDE_DIRECT_SPECULAR, XGPU_VULKAN_LT_GUIDE_INDIRECT_SPECULAR };
	struct xgpu_vulkan_image *raster[3];
	int index;

	memset(out, 0, sizeof(*out));
	if (!lt.guides_on)
		return;
	out->images[XGPU_VULKAN_LT_GUIDE_DIRECT_DIFFUSE] = lt.guide_images[0];
	out->images[XGPU_VULKAN_LT_GUIDE_DIFFUSE_ALBEDO] = lt.guide_images[1];
	out->images[XGPU_VULKAN_LT_GUIDE_SPECULAR_ALBEDO] = lt.guide_images[2];
	out->images[XGPU_VULKAN_LT_GUIDE_EMISSION] = lt.guide_images[3];
	out->valid = lt.guides_valid;
	/* (the surfaces' materials as the material pass drew them, where it did
	at the guides' size; the main draw's primary rays' otherwise) */
	if (lt.guide_images[1] && lt_raster_materials(xgpu_vulkan_image_description(lt.guide_images[1])->width,
		xgpu_vulkan_image_description(lt.guide_images[1])->height, raster))
	{
		out->images[XGPU_VULKAN_LT_GUIDE_DIFFUSE_ALBEDO] = raster[0];
		out->images[XGPU_VULKAN_LT_GUIDE_SPECULAR_ALBEDO] = raster[1];
		out->images[XGPU_VULKAN_LT_GUIDE_EMISSION] = raster[2];
		out->valid |= (1u << XGPU_VULKAN_LT_GUIDE_DIFFUSE_ALBEDO) | (1u << XGPU_VULKAN_LT_GUIDE_SPECULAR_ALBEDO) |
			(1u << XGPU_VULKAN_LT_GUIDE_EMISSION);
	}
	xgpu_vulkan_lt_indirect_guides(indirect, &indirect_valid);
	for (index = 0; index < XGPU_VULKAN_LT_INDIRECT_GUIDES; index++)
	{
		out->images[indirect_kinds[index]] = indirect[index];
		if (indirect_valid & (1u << index))
			out->valid |= 1u << indirect_kinds[index];
	}
	memcpy(out->corners, lt.guide_corners, sizeof(out->corners));
}

/* HALO_LT_GUIDE_VIEW: the guide's raw texels (RGBA16F, the replay's view),
then shown in the left half of the light the surfaces read (lt/e1.frag's
GUIDE_VIEW), the whole light: the surfaces show it by their albedo, the
lightmap left out */
static void lt_guide_view(const int32_t rectangle[4], const struct xgpu_world_ao_pass *pass,
	const struct lt_params *params, struct xgpu_vulkan_image *inputs)
{
	struct xgpu_vulkan_lt_guides guides;
	struct xgpu_vulkan_image *guide;
	const struct xgpu_vulkan_image_description *size = xgpu_vulkan_image_description(inputs);
	struct lt_params view = *params;
	int show = lt.guide_show;

	xgpu_vulkan_lt_guides_get(&guides);
	if (lt.guide_view >= XGPU_VULKAN_LT_GUIDES)
	{
		struct xgpu_vulkan_image *check[3];

		if (!xgpu_vulkan_stream_material_check(check))
			return;
		guide = check[lt.guide_view - XGPU_VULKAN_LT_GUIDES];
	}
	else
		guide = guides.images[lt.guide_view];
	if (!guide || (lt.guide_view < XGPU_VULKAN_LT_GUIDES && !(guides.valid & (1u << lt.guide_view))))
		return;
	/* (the bounce's guide at the lighting's resolution where ReSTIR GI
	draws it, xgpu_vulkan_lt_indirect.c: its texels as they are) */
	if (xgpu_vulkan_image_description(guide)->width >= size->width)
		show &= ~LT_SHOW_HALF;
	view.control[3] = LT_FINAL | LT_GUIDE_VIEW;
	view.control[2] = LT_SHOW_RAW | (show & (LT_SHOW_HALF | LT_SHOW_ALPHA_GREY | LT_SHOW_ALPHA_ONE));
	lt.guide_raw = lt_image(lt.guide_raw, XGPU_VULKAN_FORMAT_RGBA16F, size->width, size->height);
	if (lt.guide_raw)
		lt_pass_draw(lt.guide_raw, rectangle, pass, &view, &lt.copy, inputs, guide, lt.previous, lt.guides, NULL);
	view.control[2] = show;
	lt_pass_draw(lt.final, rectangle, pass, &view, &lt.pass, inputs, guide, lt.previous, lt.guides, NULL);
}

/* a half float's value, signed (lt_half's are shares, 0 to 1) */
static float lt_half_signed(uint16_t h)
{
	int exponent = (h >> 10) & 31;
	float mantissa = (float)(h & 1023), value;

	value = !exponent ? mantissa * (1.0f / 16777216.0f) : exponent == 31 ? (mantissa ? NAN : INFINITY) :
		ldexpf(1.0f + mantissa / 1024.0f, exponent - 15);
	return (h & 0x8000) ? -value : value;
}

int xgpu_vulkan_lt_guide_view_read(float **values, uint32_t *width, uint32_t *height)
{
	uint16_t *halves = NULL;
	size_t count, index;

	*values = NULL;
	if (lt.guide_view < 0 || !lt.guide_raw || xgpu_vulkan_read_halves(lt.guide_raw, 0, &halves) != 1 || !halves)
		return 0;
	*width = xgpu_vulkan_image_description(lt.guide_raw)->width;
	*height = xgpu_vulkan_image_description(lt.guide_raw)->height;
	count = (size_t)*width * *height * 4;
	*values = malloc(count * sizeof(float));
	if (*values)
		for (index = 0; index < count; index++)
			(*values)[index] = lt_half_signed(halves[index]);
	free(halves);
	return *values != NULL;
}

/* the mode the pass draws in (HALO_LT_E1's, or the game's light lists'
shipping one): on RTX the shipping pass's denoiser is DLSS Ray
Reconstruction, after the surfaces, so the pass draws its 1-spp samples as
they are (RAW), no history of its own and no denoiser of ours. lt_draw_at's
and the map's preparation's */
static int lt_mode_drawn(void)
{
	int mode = xgpu_vulkan_lt_mode();

	if (mode == XGPU_VULKAN_LT_DENOISE && xgpu_vulkan_dlss_lt_selected())
		mode = XGPU_VULKAN_LT_RAW;
	return mode;
}

/* whether the unified direct light draws (the default; HALO_LT_DI=old off) */
static int lt_di_drawn(void)
{
	return lt.di_on && lt.di_fragment && lt.di_reservoir_fragment && lt.di_level_fragment && lt.di_ris_fragment;
}

/* the indirect light's fold (ours the denoiser: the bounce counted in its
one temporal stage) */
static int lt_indirect_fold(int mode)
{
	return mode == XGPU_VULKAN_LT_DENOISE;
}

/* the main draw's pipeline: the unified direct light's or the old one's,
with the guides' outputs or without */
static const struct xgpu_vulkan_pipeline_description *lt_main_pipeline(int di, int guides)
{
	return guides ? (di ? &lt.di_guides : &lt.pass_guides) : (di ? &lt.di_pass : &lt.pass);
}

static int lt_scales(void);

/* every pipeline a frame of mode draws asked for (made by the compilers
beside the game), once, each from what its draw chooses it by: the map's
preparation's (xgpu_vulkan_lt_prepare), so that its first lit frame makes
none */
static void lt_prepare(int mode)
{
	int di;

	if (lt.prepared)
		return;
	lt_settings();
	di = lt_di_drawn();
	/* (the main draw's, and its reservoirs' and its re-shade's: the old
	pass's is the re-shade's too, and a frame's whose unified light did not
	draw, lt_draw_at's di. Each a pipeline lt_pass_draw may ask for: its
	reservoirs' two, and its RIS where it draws without reservoirs. Asked for
	in play they were made on the render thread, seconds of compiling at the
	first lit frame) */
	(void)xgpu_vulkan_pipeline_prepare(&lt.pass);
	if (di)
	{
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_pass);
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_reservoir_pass);
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_level_pass);
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_ris_pass);
	}
	lt.di_prepared = di;
	/* (the main draw's raygen kernels, made on their own threads: lt_di_wave) */
	if (di && lt.di_shade && lt.di_trace)
	{
		(void)xgpu_vulkan_trace_ready(lt.di_shade);
		(void)xgpu_vulkan_trace_ready(lt.di_trace);
	}
	/* (the reservoirs' raygen kernels: lt_reservoir_draw) */
	if (di && lt.di_level_launch && lt.di_reservoir_launch)
	{
		(void)xgpu_vulkan_trace_ready(lt.di_level_launch);
		(void)xgpu_vulkan_trace_ready(lt.di_reservoir_launch);
	}
	xgpu_vulkan_lt_sky_prepare();
	/* (with the guides: DLSS Ray Reconstruction's, the guide views') */
	if (lt.guides_on)
	{
		(void)xgpu_vulkan_pipeline_prepare(&lt.pass_guides);
		if (di)
		{
			(void)xgpu_vulkan_pipeline_prepare(&lt.di_guides);
			(void)xgpu_vulkan_pipeline_prepare(&lt.di_ris_guides);
		}
	}
	/* (without the unified light: the level's light sources' visibility,
	lt_emitter_visibility's) */
	if (!di)
		(void)xgpu_vulkan_pipeline_prepare(&lt.copy);
	/* (the lighting at a reduced resolution, where the mode may draw it so:
	lt_scaled's) */
	if (lt_scales())
	{
		(void)xgpu_vulkan_pipeline_prepare(&lt.scale_down);
		(void)xgpu_vulkan_pipeline_prepare(&lt.scale_up);
		(void)xgpu_vulkan_pipeline_prepare(&lt.scale_down_material);
	}
	/* (the denoiser's made with it, so that both are there together) */
	if (mode == XGPU_VULKAN_LT_DENOISE)
		xgpu_vulkan_denoise_prepare();
	/* (the indirect light's and the reflections') */
	xgpu_vulkan_lt_indirect_prepare(mode, lt_indirect_fold(mode));
	/* (the scene's own kernels': its instances', emitters', skinning's and
	micromaps') */
	xgpu_vulkan_rt_prepare();
	lt.prepared = 1;
}

void xgpu_vulkan_lt_prepare(void)
{
	int mode = lt_mode_drawn();

	/* (lt2: its kernels in the old pass's place, xgpu_vulkan_lt2.c) */
	if (mode && xgpu_vulkan_lt2_on())
	{
		xgpu_vulkan_lt2_prepare();
		return;
	}
	if (mode && lt_shaders())
		lt_prepare(mode);
}

/* why the last draw bound no light (xgpu_vulkan_lt_none_why) */
static const char *lt_none_why;

const char *xgpu_vulkan_lt_none_why(void)
{
	return lt_none_why;
}

static int lt_draw_at(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	const struct xgpu_vulkan_image_description *size;
	struct xgpu_vulkan_image *history, *denoised = NULL, *reservoirs = NULL, *light_image, *diffuse;
	struct xgpu_vulkan_lt_indirect_frame indirect_frame;
	struct xgpu_vulkan_denoise_final shared;
	struct lt_params params;
	int32_t rectangle[4];
	int axis, light, start, cut, di, sky_whole;
	/* (the mode in effect: HALO_LT_E1's, or, not given, the game's light
	lists' (display.ray_traced_lighting's shipping configuration: the
	denoised pass), never the setting's unread -2: tested as lt.mode, that
	ran the shipping pass as "accumulate", its history counted up to 2^20
	frames and no denoiser, so a light that went stayed in it for hundreds of
	frames) */
	/* (on RTX DLSS Ray Reconstruction in our denoiser's place, the pass's
	frame handed over below: lt_mode_drawn) */
	int mode = lt_mode_drawn();

	if (!mode)
		return 0;
	/* (what the pass reads is not what it draws into) */
	xgpu_vulkan_rt_bounce_set(NULL);
	lt_none_why = !inputs || !pass ? "no pre-pass inputs" : !cells || !block ? "no lights' cells" :
		"its kernels not made";
	if (!inputs || !pass || !cells || !block || !lt_shaders())
		return 1;
	lt_prepare(mode);
	if (!lt.dumps_read)
		lt_dumps_read();
	lt_state_frame = pass->history[1];
	/* (its pipeline made now and waited for where it is not yet: the light
	is this frame's, which the compose applies at the frame's first, never
	a frame without it; lt_pass_draw) */
	if (!xgpu_vulkan_pipeline(&lt.pass))
	{
		lt_none_why = "its pipeline not made";
		return 1;
	}
	if (!xgpu_vulkan_rt_build())
	{
		lt_none_why = xgpu_vulkan_rt_ready() ? "no scene built (no instances given, or no room)" :
			"no ray tracing";
		return 1;
	}
	/* (the visible sky's map, from its draws this frame: before every
	kernel that reads it; its tables made whole at a cut, the history begun
	again as below) */
	sky_whole = xgpu_vulkan_lt_sky_frame(!lt.kind_off[LT_KIND_SCALE_DOME] && lt.sky_light,
		!lt.previous_valid || pass->history[0] == 0.0f);
	lt_none_why = "an empty window or its images not made";
	size = xgpu_vulkan_image_description(inputs);
	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? size->height : size->width);
		int32_t low = pass->corners[axis] < 0 ? 0 : pass->corners[axis] > extent ? extent : pass->corners[axis];
		int32_t high = pass->corners[axis + 2] < low ? low : pass->corners[axis + 2] > extent ? extent :
			pass->corners[axis + 2];

		rectangle[axis] = low;
		rectangle[axis + 2] = high;
	}
	if (rectangle[2] <= rectangle[0] || rectangle[3] <= rectangle[1])
		return 1;
	lt_state_log("before", inputs);
	/* (previous the stream's still: the pre-pass's BEGIN takes the spare
	before every pass (xgpu_vulkan_lt_inputs_next), so never; were it not
	taken, the stream's left to it and ours made again, no history) */
	if (lt.spare)
	{
		lt.previous = lt.spare;
		lt.spare = NULL;
		lt.previous_valid = 0;
	}
	lt.means[0] = lt_image_with(lt.means[0], XGPU_VULKAN_FORMAT_RGBA32F, size->width, size->height, lt_wave_usage());
	lt.means[1] = lt_image_with(lt.means[1], XGPU_VULKAN_FORMAT_RGBA32F, size->width, size->height, lt_wave_usage());
	if (!lt.previous || xgpu_vulkan_image_description(lt.previous)->width != size->width ||
		xgpu_vulkan_image_description(lt.previous)->height != size->height)
		lt.previous_valid = 0;
	lt.previous = lt_image(lt.previous, XGPU_VULKAN_FORMAT_RGBA32_UINT, size->width, size->height);
	if (!lt.means[0] || !lt.means[1] || !lt.previous)
		return 1;
	memset(&params, 0, sizeof(params));
	light = lt_light(cells, block, &params);
	/* (W2: every other light, from the light table) */
	lt.ids_frame = (unsigned long)pass->history[1];
	lt_table(cells, block, light ? lt_flashlight_index(cells, block) : -1, &params);
	/* (the unified direct light, the default; HALO_LT_DI=old off: its kernel made the
	first time it is asked for; its list, groups and grid each frame) */
	if (lt_di_drawn() && !lt.di_prepared)
	{
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_pass);
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_reservoir_pass);
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_level_pass);
		(void)xgpu_vulkan_pipeline_prepare(&lt.di_ris_pass);
		lt.di_prepared = 1;
	}
	di = lt_di_drawn() && lt_di_frame(&params, light, pass, inputs);
	/* (without it this frame, its flags off: the indirect light's hits
	read the unified list only where this frame drew it, lt/di.glsl's
	di_hit_on) */
	if (!di)
	{
		lt.di_reservoirs_valid = 0;
		memset(params.di, 0, sizeof(params.di));
	}
	/* (the level's light sources: once a set, their cells' visibility;
	none drawn for the unified light, which has no use for them) */
	if (!di && lt.table && lt.emitter_counts[3] > 0 && lt.emitter_uploaded && !lt.emitter_seen)
		lt_emitter_visibility(inputs, pass, &params);
	/* (the count started again as the light comes, goes or jumps, or the
	last frame's inputs are not had, or the pre-pass has no history: a cut,
	a replay's hold begun again) */
	start = light != lt.had_light || !lt.previous_valid || pass->history[0] == 0.0f;
	/* (a cut: DLSS Ray Reconstruction's history begun again) */
	cut = !lt.previous_valid || pass->history[0] == 0.0f;
	if (cut)
		xgpu_vulkan_exposure_cut();
	if (light && lt.had_light)
	{
		float dx = params.lamp[0] - lt.last_lamp[0], dy = params.lamp[1] - lt.last_lamp[1];
		float dz = params.lamp[2] - lt.last_lamp[2];

		start |= dx * dx + dy * dy + dz * dz > LT_JUMP * LT_JUMP;
	}
	lt.had_light = light;
	memcpy(lt.last_lamp, params.lamp, sizeof(lt.last_lamp));
	lt.since_start = start ? 1 : lt.since_start + 1;
	{
		params.control[0] = mode == XGPU_VULKAN_LT_RAW || mode == XGPU_VULKAN_LT_DENOISE ? 1 :
			mode == XGPU_VULKAN_LT_E2 ? LT_E2_CAP : LT_ACCUMULATE_CAP;
		params.control[1] = light;
		params.control[2] = XGPU_DYNAMIC_LIGHTS_FLASHLIGHT_COOKIE;
		params.control[3] = (lt.unshadowed ? 0 : LT_VISIBILITY) | (start ? LT_RESET : 0);
	}
	history = lt.means[lt.current];
	lt.current ^= 1;
	xgpu_vulkan_pass_owner(LT_OWNER);
	/* (this frame's animated material values, which every draw of the pass
	reads where it evaluates a material: the reservoirs' too, whose light
	tree's emitters shade by their materials, lt/light_tree.glsl's tree_light;
	set only for the main draw, the reservoirs read another frame's copy or
	none, and the level's emitters came out dark) */
	params.owners[1] = xgpu_vulkan_rt_eval_frame_at();
	/* (the scene's instances' colours and the light tree's model emitters'
	instances, where its emitters on objects are: lt/light_tree.glsl's
	tree_corner, tree_emitter_material) */
	params.owners[2] = xgpu_vulkan_rt_instances_at();
	params.owners[3] = xgpu_vulkan_rt_emitter_slots_at();
	/* (W2's reservoirs: RIS and the temporal reuse, from the last frame's,
	which the main draw then reuses spatially; the left half the dynamic
	lights', the right half the level's light sources' (lt/e1.frag's
	LIGHTS_EMITTER_REUSE)) */
	{
		int dynamic = !di && (params.lights[2] & LT_LIGHTS_RESTIR) && lt.handled > 2 && lt.reuse_on;
		int emitters = !di && params.emitter_counts[3] > 0 && lt.reuse_on;
		int unified = di && lt.reuse_on;

		/* (the frame before's unified reservoirs, before this frame's are
		drawn into the other image: what the re-shade shades again) */
		lt.di_reshade_reservoir = lt.di_reservoirs_valid && lt.previous_valid ? lt.reservoir_current : -1;

		if (dynamic || emitters || unified)
		{
			struct lt_params reservoir_params = params;
			struct xgpu_vulkan_image *before;

			/* (three windows wide: the unified light's third part each
			pixel's dynamic heroes, lt/di.glsl's kind 2) */
			lt.reservoirs[0] = lt_image_with(lt.reservoirs[0], XGPU_VULKAN_FORMAT_RGBA32F, 3 * size->width,
				size->height, lt_reservoir_usage());
			lt.reservoirs[1] = lt_image_with(lt.reservoirs[1], XGPU_VULKAN_FORMAT_RGBA32F, 3 * size->width,
				size->height, lt_reservoir_usage());
			if (lt.reservoirs[0] && lt.reservoirs[1])
			{
				before = lt.reservoirs[lt.reservoir_current];
				lt.reservoir_current ^= 1;
				reservoirs = lt.reservoirs[lt.reservoir_current];
				if (dynamic)
				{
					reservoir_params.control[3] = LT_RESERVOIR | (start || !lt.reservoirs_valid || !lt.previous_valid ?
						LT_RESET : 0);
					lt_pass_draw(reservoirs, rectangle, pass, &reservoir_params, &lt.pass, inputs, history,
						lt.previous, lt.guides, before);
					params.lights[2] |= LT_LIGHTS_REUSE;
				}
				if (emitters)
				{
					int32_t right[4];

					right[0] = rectangle[0] + (int32_t)size->width;
					right[1] = rectangle[1];
					right[2] = rectangle[2] + (int32_t)size->width;
					right[3] = rectangle[3];
					reservoir_params.control[3] = LT_RESERVOIR | (start || !lt.emitter_reservoirs_valid ||
						!lt.previous_valid ? LT_RESET : 0);
					lt_pass_draw(reservoirs, right, pass, &reservoir_params, &lt.pass, inputs, history, lt.previous,
						lt.guides, before);
					params.lights[2] |= LT_LIGHTS_EMITTER_REUSE;
				}
				/* (the unified light's: RIS over the one list, merged
				with the frame before's by the lights' stable ids) */
				if (unified)
				{
					/* (its one shadow ray here: the frame's VISIBILITY) */
					reservoir_params.control[3] = LT_RESERVOIR | (params.control[3] & LT_VISIBILITY) |
						(start || !lt.di_reservoirs_valid || !lt.previous_valid || lt_di.static_changed ? LT_RESET : 0);
					/* (a reservoir a kind: the left part the level's light
					sources', the middle the dynamic lights', the right each
					pixel's dynamic heroes) */
					int32_t right[4], third[4];

					right[0] = rectangle[0] + (int32_t)size->width;
					right[1] = rectangle[1];
					right[2] = rectangle[2] + (int32_t)size->width;
					right[3] = rectangle[3];
					third[0] = rectangle[0] + 2 * (int32_t)size->width;
					third[1] = rectangle[1];
					third[2] = rectangle[2] + 2 * (int32_t)size->width;
					third[3] = rectangle[3];
					lt_reservoir_draw(reservoirs, rectangle, pass, &reservoir_params, &lt.di_level_pass,
						lt.di_level_launch, inputs, history, lt.previous, lt.guides, before);
					lt_reservoir_draw(reservoirs, right, pass, &reservoir_params, &lt.di_reservoir_pass,
						lt.di_reservoir_launch, inputs, history, lt.previous, lt.guides, before);
					lt_reservoir_draw(reservoirs, third, pass, &reservoir_params, &lt.di_reservoir_pass,
						lt.di_reservoir_launch, inputs, history, lt.previous, lt.guides, before);
					params.di[0] |= LT_DI_REUSE;
				}
			}
			else
				dynamic = emitters = unified = 0;
		}
		lt.reservoirs_valid = dynamic;
		lt.emitter_reservoirs_valid = emitters;
		lt.di_reservoirs_valid = unified;
	}
	/* (the main draw; with the guides, its extra outputs too: the direct
	diffuse sample, and the surfaces' materials, which read this frame's
	animated values: owners' y, set above) */
	lt.guides_valid = 0;
	memcpy(lt.guide_corners, rectangle, sizeof(lt.guide_corners));
	if (lt.guides_on)
	{
		static const uint8_t formats[LT_MAIN_GUIDES] = { XGPU_VULKAN_FORMAT_RGBA16F, XGPU_VULKAN_FORMAT_RGBA16F,
			XGPU_VULKAN_FORMAT_RGBA16F, XGPU_VULKAN_FORMAT_RGBA16F };
		int made = 1, index;

		for (index = 0; index < LT_MAIN_GUIDES; index++)
		{
			lt.guide_images[index] = lt_image_with(lt.guide_images[index], formats[index], size->width, size->height,
				lt_wave_usage());
			made = made && lt.guide_images[index];
		}
		/* (the pipeline with them made now and waited for where it is not
		yet; else, where it cannot be made, the draw as it was: the main
		draw is never left out for its guides) */
		if (made && xgpu_vulkan_pipeline(lt_main_pipeline(di, 1)))
		{
			struct lt_params main_params = params;
			struct xgpu_vulkan_image *raster[3];

			main_params.control[3] |= LT_GUIDES;
			/* (the materials the material pass drew are the guides'
			(xgpu_vulkan_lt_guides_get): its primary rays left out) */
			if (lt_raster_materials(size->width, size->height, raster))
				main_params.di[0] |= LT_DI_MATERIALS_DRAWN;
			if (!di || !lt_di_wave(lt.means[lt.current], lt.guide_images[0], &lt.guide_images[1], rectangle, pass,
				&main_params, inputs, history, lt.previous, lt.guides, reservoirs))
			{
				xgpu_vulkan_set_extra_targets(lt.guide_images, LT_MAIN_GUIDES, lt.means[lt.current]);
				lt_pass_draw(lt.means[lt.current], rectangle, pass, &main_params, lt_main_pipeline(di, 1), inputs,
					history, lt.previous, lt.guides, reservoirs);
				xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
			}
			lt.guides_valid = (1u << XGPU_VULKAN_LT_GUIDE_DIRECT_DIFFUSE) | (1u << XGPU_VULKAN_LT_GUIDE_DIFFUSE_ALBEDO) |
				(1u << XGPU_VULKAN_LT_GUIDE_SPECULAR_ALBEDO) | (1u << XGPU_VULKAN_LT_GUIDE_EMISSION);
		}
		else if (!di || !lt_di_wave(lt.means[lt.current], NULL, NULL, rectangle, pass, &params, inputs, history,
			lt.previous, lt.guides, reservoirs))
			lt_pass_draw(lt.means[lt.current], rectangle, pass, &params, lt_main_pipeline(di, 0), inputs, history,
				lt.previous, lt.guides, reservoirs);
	}
	else if (!di || !lt_di_wave(lt.means[lt.current], NULL, NULL, rectangle, pass, &params, inputs, history,
		lt.previous, lt.guides, reservoirs))
		lt_pass_draw(lt.means[lt.current], rectangle, pass, &params, lt_main_pipeline(di, 0), inputs, history,
			lt.previous, lt.guides, reservoirs);
	/* (the dynamic lights' indirect light and reflections,
	xgpu_vulkan_lt_indirect.c: the direct light and the bounce one diffuse
	signal from here) */
	memset(&indirect_frame, 0, sizeof(indirect_frame));
	indirect_frame.inputs = inputs;
	indirect_frame.previous_inputs = lt.previous;
	indirect_frame.guides = lt.guides;
	indirect_frame.table = lt.table;
	indirect_frame.direct = lt.means[lt.current];
	indirect_frame.pass = pass;
	indirect_frame.params = &params;
	indirect_frame.params_size = sizeof(params);
	indirect_frame.control_offset = offsetof(struct lt_params, control);
	indirect_frame.rectangle = rectangle;
	indirect_frame.output_corners = lt.output_corners;
	indirect_frame.mode = mode;
	indirect_frame.cap = params.control[0];
	indirect_frame.start = start;
	indirect_frame.previous_valid = lt.previous_valid;
	indirect_frame.live = (params.lights[2] & LT_LIGHTS_REAL) != 0;
	indirect_frame.hits_old = !(params.di[0] & LT_DI_ON);
	indirect_frame.fold = lt_indirect_fold(mode);
	indirect_frame.sky_whole = sky_whole;
	/* (the surfaces' albedos the material pass drew at the lighting's
	pixels: the reflections' lobes' strength read there, not traced again) */
	{
		struct xgpu_vulkan_image *raster[3];

		if (lt_raster_materials(size->width, size->height, raster))
		{
			indirect_frame.materials[0] = raster[0];
			indirect_frame.materials[1] = raster[1];
		}
	}
	diffuse = xgpu_vulkan_lt_indirect_draw(&indirect_frame);
	if (!diffuse)
		diffuse = lt.means[lt.current];
	/* (with the indirect light, twice as wide: the right half the
	reflections', xgpu_vulkan_lt_indirect_final) */
	lt.final = lt_image(lt.final, XGPU_VULKAN_FORMAT_RGBA32F, size->width * (xgpu_vulkan_lt_indirect_on() ? 2 : 1),
		size->height);
	memset(&shared, 0, sizeof(shared));
	if (mode == XGPU_VULKAN_LT_DENOISE)
	{
		/* (the denoiser: this frame's sample and the last's, this frame's
		inputs and the last's (before they are copied over), this frame's
		light kept for its re-shade) */
		int had = lt.previous_valid;

		lt.reshade_params = params;
		/* (the unified light's: the frame before's list and grid, both still
		in the table at its parity, so that the re-shade draws the very
		candidates that frame drew; a change of light is the deterministic
		gradients' to see, not a new draw of candidates) */
		lt_di_reshade(&lt.reshade_params, &params);
		/* (its object lamps the frame before's, as that frame's sample drew
		them (lt/e1.frag's lamp_texel): a lamp's light changes only in the
		deterministic gradients, by the sum of every lamp's (a shield's
		shimmer moves each of its triangles' light much and their sum
		little: a 1-spp sample of them, seen as changed, cut the history) */
		lt.reshade_params.emitter_bases[3] = params.emitter_bases[3] > 0 ? lt_object_lamps_before : 0;
		lt.reshade_params.control[3] &= ~LT_RESET;
		lt.reshade_params.control[3] |= LT_GRADIENT;
		/* (no spatial reuse in the re-shade: the last frame's reservoirs
		are not kept; RIS alone, its seed the last frame's) */
		lt.reshade_params.lights[2] &= ~(LT_LIGHTS_REUSE | LT_LIGHTS_EMITTER_REUSE);
		lt.reshade_params.di[0] &= ~(LT_DI_REUSE | LT_DI_KEPT);
		/* (the unified light's gradient pixels show their own reservoir's
		sample, so the re-shade shades that same sample again from the
		frame before's reservoirs: lt/di.glsl's main) */
		if (lt.di_reshade_reservoir >= 0 && (lt.reshade_params.di[0] & LT_DI_ON))
			lt.reshade_params.di[0] |= LT_DI_KEPT;
		{
			/* (its gradients the direct light's alone: the re-shade's,
			against the last frame's direct sample; the bounce folded in by
			its guide pass) */
			/* (ours draws the light the surfaces read itself: its last
			pass the suns' share off, the reflections' half beside it) */
			struct xgpu_vulkan_denoise_bounce bounce;
			int sun;

			bounce.image = xgpu_vulkan_lt_indirect_bounce(&bounce.phase, &bounce.only);
			shared.final = lt.final;
			shared.wide = xgpu_vulkan_lt_indirect_on();
			shared.real = (params.lights[2] & LT_LIGHTS_REAL) != 0;
			for (sun = 0; sun < params.lights[1] && sun < LT_SUNS && !shared.real; sun++)
				if (lt.texels[LT_SUN_ROW + sun][4][3] >= 0.0f)
				{
					memcpy(shared.sun[2 * shared.suns], lt.texels[LT_SUN_ROW + sun][1], sizeof(shared.sun[0]));
					memcpy(shared.sun[2 * shared.suns + 1], lt.texels[LT_SUN_ROW + sun][4], sizeof(shared.sun[0]));
					shared.suns++;
				}
			shared.specular = xgpu_vulkan_lt_indirect_specular(&shared.coverage);
			shared.result = lt_dumping();
			denoised = xgpu_vulkan_denoise_frame(diffuse, had ? history : NULL, inputs, had ? lt.previous : NULL,
				lt.guides, pass, rectangle, bounce.image ? &bounce : NULL, &shared);
		}
		xgpu_vulkan_pass_owner(LT_OWNER);
	}
	/* (W2: the light the surfaces read: the light less the suns' whole
	direct share on the structure, which the light carries (lt/e1.frag's
	cmax): less than 0 where a dynamic object shadows the sun; the light's
	history and the denoiser the one temporal stage of both) */
	light_image = denoised ? denoised : diffuse;
	if (lt.final && shared.drawn)
	{
		light_image = lt.final;
		xgpu_vulkan_lt_indirect_finished(lt.final, shared.specular_denoised);
	}
	else if (lt.final)
	{
		struct lt_params final_params = params;

		final_params.control[3] = LT_FINAL;
		lt_pass_draw(lt.final, rectangle, pass, &final_params, &lt.pass, inputs, light_image, lt.previous, lt.guides,
			NULL);
		light_image = lt.final;
		if (xgpu_vulkan_lt_indirect_on())
			xgpu_vulkan_lt_indirect_final(&indirect_frame, lt.final);
	}
	/* (HALO_LT_GUIDE_VIEW: the guide in place of the light the surfaces
	read, and its raw texels for the replay's view) */
	if (lt.guide_view >= 0 && lt.final)
		lt_guide_view(rectangle, pass, &params, inputs);
	/* (this frame's inputs kept for the next's reprojection: the image
	itself, no copy. previous is the stream's inputs from now, the same
	texels a copy would have (nothing writes the inputs between the pass
	and the pre-pass's next BEGIN: the pre-pass alone draws them, and the
	compose, the decals and the glass read them); the image previous was,
	the same size and format (made for these inputs above), the spare the
	stream draws the next frame's inputs into, every texel cleared first
	(stream_world_ao_prepass): xgpu_vulkan_lt_inputs_next. Lit at a
	reduced scale (our denoiser's, lt_scaled), the inputs are our own
	low_inputs, which the upsample reads after this: copied, as before) */
	if (inputs == lt.low_inputs)
		xgpu_vulkan_image_copy(inputs, 0, 0, lt.previous, 0, 0);
	else if (lt.previous != inputs)
	{
		lt.spare = lt.previous;
		lt.previous = inputs;
	}
	lt.previous_valid = 1;
	xgpu_vulkan_pass_owner(NULL);
	{
		if (lt_dumping())
		{
			lt_dump(rectangle, pass, &params, denoised ? denoised : diffuse, inputs);
			xgpu_vulkan_lt_indirect_dump(&indirect_frame, lt.since_start);
			/* (HALO_LT_E1_DUMP_FINAL: and the light the surfaces read, the
			suns' share in alpha) */
			if (getenv("HALO_LT_E1_DUMP_FINAL"))
				lt_dump_one(rectangle, pass, &params, light_image, inputs, 0, "_final");
		}
	}
	xgpu_vulkan_rt_bounce_set(light_image);
	lt.bound = light_image;
	lt_none_why = NULL;
	/* (DLSS Ray Reconstruction: this frame's G-buffer, for the lit picture
	the surfaces make of this light, xgpu_vulkan_dlss_lt_reconstruct) */
	if (xgpu_vulkan_dlss_lt_selected())
	{
		struct xgpu_vulkan_dlss_lt_frame handed;
		struct xgpu_vulkan_lt_guides guides;
		uint32_t albedos = (1u << XGPU_VULKAN_LT_GUIDE_DIFFUSE_ALBEDO) | (1u << XGPU_VULKAN_LT_GUIDE_SPECULAR_ALBEDO);

		xgpu_vulkan_lt_guides_get(&guides);
		memset(&handed, 0, sizeof(handed));
		handed.inputs = inputs;
		handed.guides = lt.guides;
		if ((guides.valid & albedos) == albedos)
		{
			handed.diffuse_albedo = guides.images[XGPU_VULKAN_LT_GUIDE_DIFFUSE_ALBEDO];
			handed.specular_albedo = guides.images[XGPU_VULKAN_LT_GUIDE_SPECULAR_ALBEDO];
		}
		if (guides.valid & (1u << XGPU_VULKAN_LT_GUIDE_INDIRECT_SPECULAR))
			handed.specular = guides.images[XGPU_VULKAN_LT_GUIDE_INDIRECT_SPECULAR];
		memcpy(handed.camera, pass->camera, sizeof(handed.camera));
		memcpy(handed.previous, pass->previous, sizeof(handed.previous));
		memcpy(handed.previous_corners, pass->previous_corners, sizeof(handed.previous_corners));
		memcpy(handed.rectangle, rectangle, sizeof(handed.rectangle));
		handed.reset = cut;
		xgpu_vulkan_dlss_lt_frame(&handed);
	}
	lt_state_log("after", inputs);
	if (!lt.said)
	{
		lt.said = 1;
		host_logf(HOST_LOG_INFO, "vulkan: light transport E1: the flashlight's direct light traced (%ux%u)",
			size->width, size->height);
	}
	return 1;
}

/* ---------- the lighting at a reduced resolution: its cost follows the
lighting's pixels, not the output's. Where the output has more than
LT_SCALE_PIXELS pixels (4K's 8.3 million), the pass runs, as it is, at
1/scale of the output each way (4K: 1920x1080), the scale the least whole
number that brings it within: the pre-pass's inputs and guides shrunk to a
texel each (lt/scale.frag's DOWN: the output pixel under the texel's middle,
the same every frame, its distance measured again along the texel's own ray
to that pixel's plane), the window's corners divided alike; then the light
the surfaces read upsampled to the output's pixels on each pixel's own
surface (lt/scale.frag's UP: a joint bilateral upsample by owner, plane and
normals, both halves where it is wide). The shipping pass only
(HALO_LT_E1=denoise, ours): the other modes, the reference's among them, and
DLSS Ray Reconstruction stay at the output's. HALO_LT_SCALE=N (checking)
takes N (1: the output's resolution, as before). */
#define LT_SCALE_PIXELS 2600000u

struct lt_scale_params
{
	int32_t other_corners[4];
	int32_t sizes[4];
	/* (the compose's: the fog screen's layers, lt/compose.frag's
	fog_screen_noise: their texture coordinates' rows, their colours, and x
	how many, y the times they were drawn; zero none) */
	float fog_screen_transforms[8][4];
	float fog_screen_colours[4][4];
	float fog_screen_count[4];
};
_Static_assert(LT_PARAMS_OFFSET + sizeof(struct lt_scale_params) <= 192 * 16, "the scale parameters within the uniforms");

/* whether the pass may be drawn at a reduced resolution: our denoiser's
(DLSS Ray Reconstruction upscales its own) */
static int lt_scales(void)
{
	return lt_mode_drawn() == XGPU_VULKAN_LT_DENOISE;
}

static int lt_scale_for(uint32_t width, uint32_t height)
{
	const char *given = getenv("HALO_LT_SCALE");
	int scale = 1;

	if (!lt_scales())
		return 1;
	if (given && *given)
	{
		scale = atoi(given);
		return scale < 1 ? 1 : scale > 4 ? 4 : scale;
	}
	while (scale < 4 && (uint64_t)(width / scale) * (height / scale) > LT_SCALE_PIXELS)
		scale++;
	return scale;
}

/* one of lt/scale.frag's draws over rectangle of into */
static void lt_scale_draw(struct xgpu_vulkan_image *into, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *uniforms, const struct lt_scale_params *params,
	const struct xgpu_vulkan_pipeline_description *pipeline, struct xgpu_vulkan_image *const *textures, int count,
	uint8_t label)
{
	struct xgpu_vulkan_dynamic_state dynamic;
	struct xgpu_vulkan_draw draw;
	unsigned char *bytes;
	int stage;

	memset(&draw, 0, sizeof(draw));
	draw.pipeline = xgpu_vulkan_pipeline_ready(pipeline);
	if (!draw.pipeline)
		return;
	for (stage = 0; stage < count && stage < XGPU_VULKAN_TEXTURES; stage++)
	{
		draw.textures[stage].kind = XGPU_VULKAN_IMAGE_2D;
		draw.textures[stage].sampler = lt.sampler;
		draw.textures[stage].image = textures[stage];
	}
	bytes = xgpu_vulkan_upload(192 * 16, 256, &draw.uniforms);
	if (!bytes)
		return;
	memset(bytes, 0, 192 * 16);
	memcpy(bytes, uniforms, sizeof(*uniforms));
	memcpy(bytes + LT_PARAMS_OFFSET, params, sizeof(*params));
	draw.constants = draw.uniforms;
	memset(&dynamic, 0, sizeof(dynamic));
	dynamic.viewport[0] = dynamic.scissor[0] = rectangle[0];
	dynamic.viewport[1] = dynamic.scissor[1] = rectangle[1];
	dynamic.viewport[2] = dynamic.scissor[2] = rectangle[2] - rectangle[0];
	dynamic.viewport[3] = dynamic.scissor[3] = rectangle[3] - rectangle[1];
	dynamic.depth_range[1] = 1.0f;
	draw.dynamic = &dynamic;
	draw.topology = XGPU_VULKAN_TOPOLOGY_TRIANGLES;
	draw.count = 3;
	draw.ambient_occlusion = 1;
	draw.dynamic_lights = 1;
	draw.kind[0] = LT_KIND;
	draw.kind[1] = label;
	xgpu_vulkan_set_target_views(into, NULL, 0, 1);
	xgpu_vulkan_draw(&draw);
	xgpu_vulkan_lt_work_note(pipeline, rectangle, params->sizes);
}

/* the light applied once (~/dev/rt2-material-pass.md, M3; lt/compose.frag):
the bound light (the pass's light the surfaces read, at the output's
pixels) times the material pass's albedos plus its emission, then the fog
(lt/fog.glsl: the light grid's medium, which replaces a model's own fog
and the structure's fog pass), at the pixels the material pass drew (the structure's, the
models' and the first-person weapon's), into the window's colour (into, its
XGPU_VULKAN_FORMAT_* format) over rectangle; FALSE where it was not drawn
(no light bound, no material targets this frame, or its pipeline not made),
the caller then drawing the surfaces' passes as before */
/* the compose's pipeline into a window of format (lt.compose) */
static void lt_compose_with(struct xgpu_vulkan_pipeline_description *compose, VkShaderModule kernel, uint8_t format)
{
	memset(compose, 0, sizeof(*compose));
	compose->vertex_shader = lt.vertex;
	compose->pixel_shader = kernel;
	compose->primitive_class = XGPU_VULKAN_CLASS_TRIANGLES;
	/* (the colour alone: the window's alpha as the passes left it) */
	compose->color_mask = 7;
	compose->color_format = format;
	compose->samples = 1;
}

#define LT_COMPOSE_FORMATS 4

static void lt_compose_described(uint8_t format)
{
	/* (its kernel read once a kernels' generation: a reload's own, as at
	the start; read for each window's format in turn, its file was opened
	and the kernel hashed twice a frame, and a reload never took it) */
	static VkShaderModule kernel, pending;
	static unsigned kernel_generation, kernel_reloads;
	/* (the windows' formats it has drawn into: a live reload's kernel taken
	once its pipeline for each is made) */
	static uint8_t formats[LT_COMPOSE_FORMATS];
	static int format_count;
	unsigned reloads = xgpu_vulkan_lt_shaders_reloads();
	int k;

	for (k = 0; k < format_count && formats[k] != format; k++)
		;
	if (k == format_count && format_count < LT_COMPOSE_FORMATS)
		formats[format_count++] = format;
	if (kernel_generation != lt_generation)
	{
		/* (the old pass made again, the replay's reload: taken now) */
		kernel = xgpu_vulkan_lt_kernel("compose.frag");
		kernel_generation = lt_generation;
		kernel_reloads = reloads;
		pending = VK_NULL_HANDLE;
		lt.compose.pixel_shader = VK_NULL_HANDLE;
	}
	else if (kernel_reloads != reloads)
	{
		/* (a live reload, debug.agent_link's: the kernel changed only
		where its words did, modules being the same for the same words,
		xgpu_vulkan_shader; its pipelines made apart, the one before drawn
		until they are, never a frame waiting for a compiler) */
		VkShaderModule now = xgpu_vulkan_lt_kernel("compose.frag");

		kernel_reloads = reloads;
		pending = now && now != kernel ? now : VK_NULL_HANDLE;
	}
	if (pending)
	{
		int ready = 1;

		for (k = 0; k < format_count; k++)
		{
			struct xgpu_vulkan_pipeline_description next;

			lt_compose_with(&next, pending, formats[k]);
			if (!xgpu_vulkan_pipeline_ready(&next))
			{
				(void)xgpu_vulkan_pipeline_prepare(&next);
				ready = 0;
			}
		}
		if (ready || !kernel)
		{
			kernel = pending;
			pending = VK_NULL_HANDLE;
			lt.compose.pixel_shader = VK_NULL_HANDLE;
			host_logf(HOST_LOG_INFO, "vulkan: light transport: the reloaded compose drawn from this frame");
		}
	}
	if (lt.compose.pixel_shader && lt.compose.color_format == format)
		return;
	lt_compose_with(&lt.compose, kernel, format);
}

void xgpu_vulkan_lt_compose_prepare(uint8_t format)
{
	if (!lt_mode_drawn() || !lt_shaders())
		return;
	lt_compose_described(format);
	if (lt.compose.pixel_shader)
		(void)xgpu_vulkan_pipeline_prepare(&lt.compose);
}

int xgpu_vulkan_lt_compose(struct xgpu_vulkan_image *into, uint8_t format, const int32_t rectangle[4],
	const struct xgpu_world_ao_pass *pass, struct xgpu_vulkan_image *inputs, struct xgpu_vulkan_image *decals,
	int decals_alone)
{
	struct xgpu_vulkan_image *materials[3], *textures[7];
	struct lt_scale_params params;
	_Static_assert(XGPU_VULKAN_TEXTURES >= 7, "the compose's seven textures (the decals' light at binding 6) bound");

	struct xgpu_vulkan_image *light = xgpu_vulkan_rt_bounce_image();
	struct xgpu_vulkan_image *fog = xgpu_vulkan_stream_material_fog();

	/* (a reload's kernels made again here too: with lt2 the pass's own
	draw, which makes them, does not run) */
	if (xgpu_vulkan_lt2_on())
		(void)lt_shaders();
	if (!lt.made || !light || !into || !inputs || !fog || !decals || !xgpu_vulkan_stream_material_targets(materials))
		return 0;
	lt_compose_described(format);
	/* (its pipeline made now and waited for where it is not yet: never a
	frame without it; made at the map's preparation,
	xgpu_vulkan_lt_compose_prepare) */
	if (!lt.compose.pixel_shader || !xgpu_vulkan_pipeline(&lt.compose))
		return 0;
	textures[0] = light;
	textures[1] = materials[0];
	textures[2] = materials[1];
	textures[3] = materials[2];
	textures[4] = inputs;
	textures[5] = fog;
	textures[6] = decals;
	memset(&params, 0, sizeof(params));
	params.sizes[0] = decals_alone != 0;
	/* (lt2: the lights' highlight in the light's left half's alpha, at the
	specular pass's albedo, lt/compose.frag; never the old pass's light) */
	params.sizes[1] = xgpu_vulkan_lt2_on() ? 1 : 0;
	/* (HALO_LT2_HIGHLIGHT_VIEW, checking, lt2 alone: 1 the lights' highlight
	times the specular pass's albedo alone, 2 that albedo, 3 the highlight,
	in the compose's place: lt/compose.frag) */
	{
		static unsigned seen;
		static int view;

		if (xgpu_vulkan_lt2_settings_fresh(&seen))
		{
			const char *given = getenv("HALO_LT2_HIGHLIGHT_VIEW");

			view = given ? atoi(given) : 0;
			if (view < 0 || view > 3)
				view = 0;
		}
		params.sizes[2] = params.sizes[1] ? view : 0;
	}
	memcpy(params.fog_screen_transforms, lt.fog_screen.transforms, sizeof(params.fog_screen_transforms));
	memcpy(params.fog_screen_colours, lt.fog_screen.colours, sizeof(params.fog_screen_colours));
	params.fog_screen_count[0] = lt.fog_screen.layers;
	params.fog_screen_count[1] = lt.fog_screen.fans;
	lt_scale_draw(into, rectangle, pass, &params, &lt.compose, textures, 7, 'C');
	return 1;
}

void xgpu_vulkan_lt_fog_screen(const struct xgpu_vulkan_lt_fog_screen *screen)
{
	static const float none[4];

	if (screen && screen->layers > 0.0f && screen->fans > 0.0f)
		lt.fog_screen = *screen;
	else
		memset(&lt.fog_screen, 0, sizeof(lt.fog_screen));
	xgpu_vulkan_lt_fog_screen_ramp(lt.fog_screen.layers > 0.0f ? lt.fog_screen.ramp : none);
}

/* a window's corners (or a rectangle) at 1/scale, clamped to extent */
static void lt_scale_corners(const int32_t from[4], int scale, uint32_t width, uint32_t height, int32_t to[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		int32_t extent = (int32_t)(axis ? height : width);
		int32_t low = from[axis] < 0 ? 0 : from[axis] / scale;
		int32_t high = from[axis + 2] < 0 ? 0 : (from[axis + 2] + scale - 1) / scale;

		to[axis] = low > extent ? extent : low;
		to[axis + 2] = high > extent ? extent : high;
	}
}

/* the pass at 1/scale of the output (0: not drawn so, the caller draws it at the output's) */
static int lt_scaled(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block, int scale)
{
	const struct xgpu_vulkan_image_description *size = xgpu_vulkan_image_description(inputs);
	struct xgpu_world_ao_pass low_pass = *pass;
	struct xgpu_vulkan_image *full_guides = lt.guides, *light;
	struct lt_scale_params params;
	uint32_t width = (size->width + (uint32_t)scale - 1) / (uint32_t)scale;
	uint32_t height = (size->height + (uint32_t)scale - 1) / (uint32_t)scale;
	int32_t whole[4], rectangle[4];
	int drawn, wide, half;

	if (!lt_shaders() || !full_guides || !lt.scale_down.pixel_shader || !lt.scale_up.pixel_shader)
		return 0;
	/* (made now and waited for where they are not yet: the light at the
	scale it is lit at from the first frame, never a frame of it at the
	output's for a pipeline still compiling) */
	if (!xgpu_vulkan_pipeline(&lt.scale_down) || !xgpu_vulkan_pipeline(&lt.scale_up))
		return 0;
	lt.low_inputs = lt_image(lt.low_inputs, XGPU_VULKAN_FORMAT_RGBA32_UINT, width, height);
	lt.low_guides = lt_image(lt.low_guides, XGPU_VULKAN_FORMAT_RGBA32_UINT, width, height);
	if (!lt.low_inputs || !lt.low_guides)
		return 0;
	whole[0] = whole[1] = 0;
	whole[2] = (int32_t)size->width;
	whole[3] = (int32_t)size->height;
	lt_scale_corners(pass->corners, scale, width, height, low_pass.corners);
	lt_scale_corners(pass->previous_corners, scale, width, height, low_pass.previous_corners);
	lt_scale_corners(whole, scale, width, height, rectangle);
	/* (the inputs and guides at the lighting's pixels) */
	xgpu_vulkan_pass_owner(LT_OWNER);
	memset(&params, 0, sizeof(params));
	memcpy(params.other_corners, pass->corners, sizeof(params.other_corners));
	params.sizes[0] = (int32_t)size->width;
	params.sizes[1] = (int32_t)width;
	{
		struct xgpu_vulkan_image *textures[2] = { inputs, full_guides };

		xgpu_vulkan_set_motion_target(lt.low_guides, lt.low_inputs);
		lt_scale_draw(lt.low_inputs, rectangle, &low_pass, &params, &lt.scale_down, textures, 2, 'D');
		xgpu_vulkan_set_motion_target(NULL, NULL);
	}
	/* (the material pass's targets, the same pixels' point copies: the
	guides' albedos and emission, xgpu_vulkan_lt_guides_get) */
	lt.low_materials_valid = 0;
	{
		struct xgpu_vulkan_image *materials[3];
		int k, made = xgpu_vulkan_stream_material_targets(materials) && lt.scale_down_material.pixel_shader;

		for (k = 0; made && k < 3; k++)
		{
			lt.low_materials[k] = lt_image(lt.low_materials[k], XGPU_VULKAN_FORMAT_RGBA16F, width, height);
			made = lt.low_materials[k] != NULL;
		}
		/* (its pipeline made now and waited for where it is not yet: never
		a frame without the copy) */
		if (made && !xgpu_vulkan_pipeline(&lt.scale_down_material))
			made = 0;
		if (made)
		{
			xgpu_vulkan_set_extra_targets(&lt.low_materials[1], 2, lt.low_materials[0]);
			lt_scale_draw(lt.low_materials[0], rectangle, &low_pass, &params, &lt.scale_down_material, materials, 3,
				'M');
			xgpu_vulkan_set_extra_targets(NULL, 0, NULL);
			lt.low_materials_valid = 1;
		}
	}
	xgpu_vulkan_pass_owner(NULL);
	/* (the pass as it is, at them) */
	lt.guides = lt.low_guides;
	lt.bound = NULL;
	drawn = lt_draw_at(lt.low_inputs, &low_pass, cells, block);
	lt.guides = full_guides;
	light = lt.bound;
	if (!drawn || !light)
		return 1;
	/* (the light the surfaces read at the output's pixels, both halves
	where it is wide) */
	wide = xgpu_vulkan_image_description(light)->width >= 2 * width;
	lt.full = lt_image(lt.full, XGPU_VULKAN_FORMAT_RGBA16F, size->width * (wide ? 2 : 1), size->height);
	if (!lt.full)
	{
		xgpu_vulkan_rt_bounce_set(NULL);
		return 1;
	}
	xgpu_vulkan_pass_owner(LT_OWNER);
	memcpy(params.other_corners, low_pass.corners, sizeof(params.other_corners));
	params.sizes[2] = wide;
	for (half = 0; half < (wide ? 2 : 1); half++)
	{
		struct xgpu_vulkan_image *textures[5] = { inputs, full_guides, lt.low_inputs, lt.low_guides, light };
		int32_t at[4];
		int axis;

		for (axis = 0; axis < 2; axis++)
		{
			int32_t extent = (int32_t)(axis ? size->height : size->width);

			at[axis] = pass->corners[axis] < 0 ? 0 : pass->corners[axis] > extent ? extent : pass->corners[axis];
			at[axis + 2] = pass->corners[axis + 2] < at[axis] ? at[axis] : pass->corners[axis + 2] > extent ? extent :
				pass->corners[axis + 2];
		}
		at[0] += half * (int32_t)size->width;
		at[2] += half * (int32_t)size->width;
		if (at[2] > at[0] && at[3] > at[1])
			lt_scale_draw(lt.full, at, pass, &params, &lt.scale_up, textures, 5, 'U');
	}
	xgpu_vulkan_pass_owner(NULL);
	xgpu_vulkan_rt_bounce_set(lt.full);
	if (lt.scale_said != scale)
	{
		lt.scale_said = scale;
		host_logf(HOST_LOG_INFO, "vulkan: light transport: lit at 1/%d of the output (%ux%u for %ux%u), upsampled on "
			"each pixel's surface", scale, width, height, size->width, size->height);
	}
	return 1;
}

void xgpu_vulkan_lt_drawn(const int32_t corners[4], const float conversion[2][4], const float viewport_scale[4],
	const float viewport_offset[4], float screen_offset, const int32_t viewport[4], float drawn[4])
{
	int axis;

	for (axis = 0; axis < 2; axis++)
	{
		/* (the conversion: v = sign (c[-38] clip / w + c[-37] + shift -
		viewport_offset) / viewport_scale, a scale of 0 taken as 1 as the
		shaders take it; y turned down, and g's y is the screen's down, the
		clip's up turned, so its sign cancels in the scale) */
		double scale = viewport_scale[axis] != 0.0f ? (double)viewport_scale[axis] : 1.0;
		double sign = axis ? -1.0 : 1.0;
		double shift = axis ? 0.5 : 0.5 + (double)screen_offset;
		double gain = (double)conversion[0][axis] / scale;
		double offset = sign * ((double)conversion[1][axis] + shift - (double)viewport_offset[axis]) / scale;
		/* (v -1 to 1 over the viewport's pixels, s over the corners') */
		double low = (double)viewport[axis], size = (double)viewport[axis + 2];
		double window_low = (double)corners[axis], window_size = (double)(corners[axis + 2] - corners[axis]);

		drawn[axis] = (float)(gain * size / window_size);
		drawn[axis + 2] = (float)((2.0 * (low - window_low) + size * (offset + 1.0)) / window_size - 1.0);
	}
}

void xgpu_vulkan_lt_drawn_camera(float camera[4][4], const float drawn[4])
{
	float middle[3];
	int k;

	/* (g = (s - B) / A: the ray at s is camera[1] + camera[2] g.x +
	camera[3] g.y) */
	for (k = 0; k < 3; k++)
		middle[k] = camera[1][k] - camera[2][k] * drawn[2] / drawn[0] - camera[3][k] * drawn[3] / drawn[1];
	for (k = 0; k < 3; k++)
	{
		camera[1][k] = middle[k];
		camera[2][k] /= drawn[0];
		camera[3][k] /= drawn[1];
	}
}

/* (the frame before's drawn map, its previous camera's; 0 none yet) */
static float lt_drawn_before[4];
static int lt_drawn_before_set;

void xgpu_vulkan_lt_drawn_pass(struct xgpu_world_ao_pass *pass, const float drawn[4])
{
	xgpu_vulkan_lt_drawn_camera(pass->camera, drawn);
	if (lt_drawn_before_set)
		xgpu_vulkan_lt_drawn_camera(pass->previous, lt_drawn_before);
	memcpy(lt_drawn_before, drawn, sizeof(lt_drawn_before));
	lt_drawn_before_set = 1;
}

int xgpu_vulkan_lt_draw(struct xgpu_vulkan_image *inputs, const struct xgpu_world_ao_pass *pass,
	const unsigned char *cells, const struct xgpu_dynamic_lights_block *block)
{
	/* (lt2, HALO_LT2=1: the new pipeline's frame in this pass's place) */
	if (xgpu_vulkan_lt_mode() && xgpu_vulkan_lt2_on())
		return xgpu_vulkan_lt2_draw(inputs, pass, cells, block);
	int scale = inputs ? lt_scale_for(xgpu_vulkan_image_description(inputs)->width,
		xgpu_vulkan_image_description(inputs)->height) : 1;

	lt.scale = scale;
	if (pass)
		memcpy(lt.output_corners, pass->corners, sizeof(lt.output_corners));
	if (scale > 1 && pass && cells && block && lt_scaled(inputs, pass, cells, block, scale))
		return 1;
	return lt_draw_at(inputs, pass, cells, block);
}

/* ---------- checkpoints (the replay's rt_checkpoint, tools/rt2_bench.py):
every piece of the pass's frame-to-frame state (xgpu_vulkan_lt_images' images,
the pass's, the bounce's and the denoiser's CPU histories, the level's light
sources' tables) kept at a frame, and put back at the same point of a later
play of the recording, which then draws the frames after it as the first
play did. Asked from any thread between frames; done on the render thread at
the next frame's pre-pass (xgpu_vulkan_lt_checkpoint_service). */

/* the pass's own CPU history: what lt_restart begins again */
struct lt_history
{
	int previous_valid, current, had_light;
	float last_lamp[3];
	unsigned long since_start;
	struct lt_params reshade_params;
	unsigned char first_person[LT_TABLE_ROWS];
	int handled;
	float texels[LT_TABLE_ROWS][LT_TABLE_TEXELS][4];
	float previous_texels[LT_TABLE_ROWS][LT_TABLE_TEXELS][4];
	int previous_rows;
	uint32_t ids[2][LT_TABLE_ROWS][2];
	int rows[2], ids_current, reservoir_current, reservoirs_valid, emitter_reservoirs_valid, di_reservoirs_valid;
	int di_reshade_reservoir;
	unsigned long ids_frame;
	int live, emitter_version, emitter_uploaded, emitter_seen, emitter_solved;
	float emitter_grid[4];
	int32_t emitter_counts[4], emitter_bases[4];
};

#define LT_HISTORY_FIELDS(X) X(previous_valid) X(current) X(had_light) X(last_lamp) X(since_start) X(reshade_params) \
	X(first_person) X(handled) X(texels) X(previous_texels) X(previous_rows) X(ids) X(rows) X(ids_current) \
	X(reservoir_current) X(reservoirs_valid) X(emitter_reservoirs_valid) X(di_reservoirs_valid) X(di_reshade_reservoir) X(ids_frame) X(live) X(emitter_version) \
	X(emitter_uploaded) X(emitter_seen) X(emitter_solved) X(emitter_grid) X(emitter_counts) X(emitter_bases)

/* the pass's file-scope histories kept as they are: the unified light's
(its list's rows, ids, parity and grid, the re-shade's frame before), the
lamps' stable keys and the frame before's lamps. Begun again on a restore,
the unified light's reservoirs and grid restarted cold beside the
denoiser's warm history, which a held frame then took 30 plays to settle */
#define LT_STATIC_FIELDS(X) X(lt_di) X(lt_di_hash_rows) X(lt_di_hash_keys) X(lt_di_before) X(lt_di_before_valid) \
	X(lt_lamp_keys) X(lt_lamp_key_count) X(lt_lamp_was) X(lt_lamp_was_count) X(lt_lamp_next_key) \
	X(lt_object_lamp_was) X(lt_object_lamp_was_keys) X(lt_object_lamp_was_count) X(lt_drawn_before) \
	X(lt_drawn_before_set)

struct lt_statics
{
#define X(name) unsigned char name[sizeof(name)];
	LT_STATIC_FIELDS(X)
#undef X
};

static struct
{
	int asked, valid;
	/* the images kept (NULL: none there), by xgpu_vulkan_lt_images' order */
	int count;
	struct xgpu_vulkan_image *images[XGPU_VULKAN_LT_IMAGES_MOST];
	struct lt_history history;
	struct lt_statics *statics;
	/* the light sources' tables (their visibility's weights in them) */
	float emitter_texels[LT_EMITTER_TEXELS][4];
	float emitter_cell_final[LT_EMITTER_CELLS_MAXIMUM][LT_EMITTER_CELL_GROUPS];
	/* the object lamps' (each window's this frame and the frame before's) */
	float object_lamp_rows[4][1 + 2 * LT_OBJECT_LAMP_ROWS][LT_TABLE_TEXELS][4];
	float object_lamp_texels[LT_OBJECT_LAMPS * 4][4];
	int object_lamps_before;
	void *indirect, *denoise;
	unsigned long saves, restores;
} lt_checkpoint;

void xgpu_vulkan_lt_checkpoint_ask(int what)
{
	__atomic_store_n(&lt_checkpoint.asked, what, __ATOMIC_RELEASE);
}

int xgpu_vulkan_lt_checkpoint_pending(void)
{
	return __atomic_load_n(&lt_checkpoint.asked, __ATOMIC_ACQUIRE);
}

int xgpu_vulkan_lt_checkpoint_valid(void)
{
	return lt_checkpoint.valid;
}

/* an image of the pass's let go, never one the sets still name */
static void lt_checkpoint_free(struct xgpu_vulkan_image *image)
{
	if (!image)
		return;
	if (xgpu_vulkan_rt_bounce_bound(image))
		xgpu_vulkan_rt_bounce_set(NULL);
	if (image == lt.forward_table)
		xgpu_vulkan_lt_table_set(NULL);
	xgpu_vulkan_image_destroy(image);
}

/* a copy of image (its description's, its first level and layer) */
static struct xgpu_vulkan_image *lt_checkpoint_copy(struct xgpu_vulkan_image *image, struct xgpu_vulkan_image *into)
{
	const struct xgpu_vulkan_image_description *given = xgpu_vulkan_image_description(image);
	const struct xgpu_vulkan_image_description *had = into ? xgpu_vulkan_image_description(into) : NULL;

	if (!had || had->format != given->format || had->width != given->width || had->height != given->height)
	{
		struct xgpu_vulkan_image_description description = *given;

		lt_checkpoint_free(into);
		description.usage |= XGPU_VULKAN_USAGE_SAMPLED | XGPU_VULKAN_USAGE_TARGET;
		into = xgpu_vulkan_image_create(&description);
		if (!into)
			return NULL;
	}
	xgpu_vulkan_image_copy(image, 0, 0, into, 0, 0);
	return into;
}

static void lt_checkpoint_save(void)
{
	struct xgpu_vulkan_lt_image images[XGPU_VULKAN_LT_IMAGES_MOST];
	int count = xgpu_vulkan_lt_images(images, XGPU_VULKAN_LT_IMAGES_MOST), index;

	for (index = 0; index < XGPU_VULKAN_LT_IMAGES_MOST; index++)
	{
		struct xgpu_vulkan_image *image = index < count ? *images[index].image : NULL;

		if (image)
			lt_checkpoint.images[index] = lt_checkpoint_copy(image, lt_checkpoint.images[index]);
		else
		{
			if (lt_checkpoint.images[index])
				xgpu_vulkan_image_destroy(lt_checkpoint.images[index]);
			lt_checkpoint.images[index] = NULL;
		}
	}
	lt_checkpoint.count = count;
#define X(field) memcpy(&lt_checkpoint.history.field, &lt.field, sizeof(lt.field));
	LT_HISTORY_FIELDS(X)
#undef X
	memcpy(lt_checkpoint.emitter_texels, lt_emitter_texels, sizeof(lt_emitter_texels));
	memcpy(lt_checkpoint.emitter_cell_final, lt_emitter_cell_final, sizeof(lt_emitter_cell_final));
	memcpy(lt_checkpoint.object_lamp_rows, lt_object_lamp_kept, sizeof(lt_object_lamp_kept));
	memcpy(lt_checkpoint.object_lamp_texels, lt_object_lamp_texels, sizeof(lt_object_lamp_texels));
	lt_checkpoint.object_lamps_before = lt_object_lamps_before;
	if (!lt_checkpoint.statics)
		lt_checkpoint.statics = malloc(sizeof(*lt_checkpoint.statics));
	if (lt_checkpoint.statics)
	{
#define X(name) memcpy(lt_checkpoint.statics->name, &name, sizeof(name));
		LT_STATIC_FIELDS(X)
#undef X
	}
	free(lt_checkpoint.indirect);
	free(lt_checkpoint.denoise);
	lt_checkpoint.indirect = malloc(xgpu_vulkan_lt_indirect_history(NULL, 0));
	lt_checkpoint.denoise = malloc(xgpu_vulkan_denoise_history(NULL, 0));
	lt_checkpoint.valid = lt_checkpoint.indirect && lt_checkpoint.denoise && lt_checkpoint.statics;
	if (lt_checkpoint.valid)
	{
		xgpu_vulkan_lt_indirect_history(lt_checkpoint.indirect, 0);
		xgpu_vulkan_denoise_history(lt_checkpoint.denoise, 0);
	}
	lt_checkpoint.saves++;
}

static void lt_checkpoint_restore(void)
{
	struct xgpu_vulkan_lt_image images[XGPU_VULKAN_LT_IMAGES_MOST];
	int count = xgpu_vulkan_lt_images(images, XGPU_VULKAN_LT_IMAGES_MOST), index;

	if (!lt_checkpoint.valid || count != lt_checkpoint.count)
	{
		host_logf(HOST_LOG_WARN, "vulkan: light transport: no checkpoint to restore");
		return;
	}
	/* (a reload since begins the pass, its bounce and its denoiser again
	first, at their next draw: done now, before what is put back, never
	after it) */
	(void)lt_shaders();
	xgpu_vulkan_lt_indirect_settle();
	xgpu_vulkan_denoise_settle();
	/* (what those let go of, the pass's whole set after a reload, is only
	queued to be freed after the submission being recorded; the frames
	played since without their GPU work submitted nothing, so it is still on
	the GPU. Freed now, before the set is made again below: otherwise the
	old set, the kept one and the new one at once, more than 12 GB at 4K,
	and the device ran out of memory) */
	xgpu_vulkan_wait(xgpu_vulkan_fence());
#define X(field) memcpy(&lt.field, &lt_checkpoint.history.field, sizeof(lt.field));
	LT_HISTORY_FIELDS(X)
#undef X
	memcpy(lt_emitter_texels, lt_checkpoint.emitter_texels, sizeof(lt_emitter_texels));
	memcpy(lt_emitter_cell_final, lt_checkpoint.emitter_cell_final, sizeof(lt_emitter_cell_final));
	memcpy(lt_object_lamp_kept, lt_checkpoint.object_lamp_rows, sizeof(lt_object_lamp_kept));
	memcpy(lt_object_lamp_texels, lt_checkpoint.object_lamp_texels, sizeof(lt_object_lamp_texels));
	lt_object_lamps_before = lt_checkpoint.object_lamps_before;
#define X(name) memcpy(&name, lt_checkpoint.statics->name, sizeof(name));
	LT_STATIC_FIELDS(X)
#undef X
	xgpu_vulkan_lt_indirect_history(lt_checkpoint.indirect, 1);
	xgpu_vulkan_denoise_history(lt_checkpoint.denoise, 1);
	/* (each image's contents put back where the pass has it; made where it
	has none, let go of where the play kept none; the pre-pass's guides the
	stream's own, never let go of) */
	for (index = 0; index < count; index++)
	{
		struct xgpu_vulkan_image *kept = lt_checkpoint.images[index], **slot = images[index].image;
		int owned = slot != &lt.guides && strncmp(images[index].name, "prepass.", 8);

		if (kept)
		{
			struct xgpu_vulkan_image *into = lt_checkpoint_copy(kept, *slot);

			if (into != *slot && !owned)
			{
				/* (another size: the stream's makes its own again) */
				lt_checkpoint_free(into);
				continue;
			}
			*slot = into;
		}
		else if (*slot && owned)
		{
			lt_checkpoint_free(*slot);
			*slot = NULL;
		}
	}
	lt_checkpoint.restores++;
}

void xgpu_vulkan_lt_checkpoint_service(void)
{
	int asked = __atomic_load_n(&lt_checkpoint.asked, __ATOMIC_ACQUIRE);

	lt_work_turn();
	if (!asked)
		return;
	if (asked == 1)
		lt_checkpoint_save();
	else if (asked == 2)
		lt_checkpoint_restore();
	else if (asked == 3)
	{
		/* (let go of) */
		int index;

		for (index = 0; index < XGPU_VULKAN_LT_IMAGES_MOST; index++)
		{
			xgpu_vulkan_image_destroy(lt_checkpoint.images[index]);
			lt_checkpoint.images[index] = NULL;
		}
		lt_checkpoint.valid = 0;
	}
	__atomic_store_n(&lt_checkpoint.asked, 0, __ATOMIC_RELEASE);
}
