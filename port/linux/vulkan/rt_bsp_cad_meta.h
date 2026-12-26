/*
RT_BSP_CAD_META.H

Generic Metadata-Driven 2K Architectural CAD-Tile Recipe Format (Pure Data).
Zero texture packs, zero per-tile GLSL code: each architectural tile is described by a
compact array of 48-byte CAD primitives (struct bsp_cad_op) uploaded as a tiny SSBO to
ONE single generic GPU baker (lt/lt2_surface_bake_bsp_cad.comp), which synthesizes true
2048x2048 / 2048x512 (Albedo, Normal+Height, ORM) maps at map load while sampling Bungie's
retail bitmap strictly through a low-frequency color/weathering anchor (eliminating 2001
128px/256px DXT1 pixel mud while preserving exact Halo art direction & palette).

Astra Wave 12+ authors new tiles simply by adding compact metadata entries here (or in
JSON compiled into this format).
*/

#ifndef RT_BSP_CAD_META_H
#define RT_BSP_CAD_META_H

#include <stdint.h>

/* Universal physical base material IDs (evaluated by lt2_surface_bake_bsp_cad.comp): */
#define BSP_CAD_MAT_ROLLED_STEEL       0u /* Brushed battleship-grey cold-rolled steel (r=0.26..0.38, m=0.80) */
#define BSP_CAD_MAT_FORGED_GUNMETAL    1u /* Dark structural I-beam / gunmetal steel (r=0.22..0.36, m=0.86) */
#define BSP_CAD_MAT_ENAMEL_PAINT       2u /* Matte-satin military powder-coat bulkhead (r=0.52..0.64, m=0.05) */
#define BSP_CAD_MAT_ANODIZED_TITANIUM  3u /* Forerunner satin machined titanium alloy (r=0.26..0.40, m=0.78) */
#define BSP_CAD_MAT_COV_NANOLAMINATE   4u /* Covenant curved satin iridescent alloy (r=0.16..0.28, m=0.84) */
#define BSP_CAD_MAT_INDUSTRIAL_RUBBER  5u /* Matte vulcanized gasket / deck tread (r=0.78..0.88, m=0.00) */
#define BSP_CAD_MAT_HAZARD_ENAMEL      6u /* Satin-gloss yellow/red safety stripe enamel (r=0.30..0.44, m=0.04) */
#define BSP_CAD_MAT_CONCRETE_STONE     7u /* Matte weathered concrete / masonry (r=0.72..0.90, m=0.00) */

/* Coated Autumn plate, dark structural primer and warm interior powder coat. */
#define BSP_CAD_MAT_DECK_COAT          8u
#define BSP_CAD_MAT_FRAME_COAT         9u
#define BSP_CAD_MAT_WALL_COAT         10u

/* Generic CAD Primitive Opcodes (encoded in op.p0[0] as float integer): */
#define BSP_CAD_OP_ZONE_RECT           1.0f /* a=(u0,v0,u1,v1), b=(mat_id, height_off, chamfer, wear_or_luma) */
#define BSP_CAD_OP_SEAM_H              2.0f /* a=(u0,u1,v_pos,half_w), b=(chamfer_w, depth, edge_wear, 0) */
#define BSP_CAD_OP_SEAM_V              3.0f /* a=(v0,v1,u_pos,half_w), b=(chamfer_w, depth, edge_wear, 0) */
#define BSP_CAD_OP_BOLT                4.0f /* a=(u,v,rad_u,rad_v), b=(style[0=slot,1=hex,2=rivet], angle_rad, pocket_depth, 0) */
#define BSP_CAD_OP_LOUVER_BOX          5.0f /* a=(u0,v0,u1,v1), b=(slat_count, frame_w, depth, mat_id) */
#define BSP_CAD_OP_STRIPE_RECT         6.0f /* a=(u0,v0,u1,v1), b=(r, g, b, wear_chip_strength) */
#define BSP_CAD_OP_SEAM_SEG            7.0f /* a=(u0,v0,u1,v1), b=(half_w, chamfer_w, depth, edge_wear) */
#define BSP_CAD_OP_GREEBLE_GRID        8.0f /* a=(u0,v0,u1,v1), b=(grid_u, grid_v, depth, seed) */
#define BSP_CAD_OP_CHEVRON_BOX         9.0f /* a=(u0,v0,u1,v1), b=(u_cyc, v_cyc, phase, frac), c.yzw=color2 */
#define BSP_CAD_OP_SLOT_ROW           10.0f /* a=(u0,v0,u1,v1), b=(signed_count, pitch, bevel, depth) */
#define BSP_CAD_OP_ELLIPSE_CHANNEL    11.0f /* a=(u0,v0,u1,v1), b=(hw, bevel, depth, polish), c.y=rad, c.zw=u_span */

/* 48-byte std430-aligned CAD primitive (matches struct CadOp in lt2_surface_bake_bsp_cad.comp):
 *   a = vec4 geometry bounds / coordinates in [0, 1] UV space
 *   b = vec4 material / bevel / style parameters
 *   c = vec4 (opcode, aux0, aux1, aux2) -> 48 bytes total for maximum clarity & headroom! */
struct bsp_cad_op
{
	float a[4];
	float b[4];
	float c[4]; /* c[0] = opcode; c[1..3] = optional linear RGB override (negative = use retail low-freq) */
};

struct bsp_cad_recipe
{
	uint32_t profile_id;
	uint32_t bake_w;
	uint32_t bake_h;
	uint32_t base_mat;
	float aspect_u;         /* physical UV tiling aspect ratio U:V (e.g. 4.0 for 2048x512 trim sheets) */
	float retail_color_w;   /* blend of low-freq retail color into base material [0..1] */
	float base_rgb[3];      /* clean fallback / anchor sRGB tint */
	const struct bsp_cad_op *ops;
	uint32_t op_count;
	float weathering;       /* 0.0 = clean interior, 0.7..1.0 = sun-baked weathered exterior */
};

/* Helper initializers (pure C11 compound literals, zero runtime cost) */
#define CAD_ZONE(u0,v0,u1,v1, mat, hoff, cham, wear, r,g,b) \
	{ { (u0),(v0),(u1),(v1) }, { (float)(mat),(hoff),(cham),(wear) }, { BSP_CAD_OP_ZONE_RECT,(r),(g),(b) } }
#define CAD_SEAM_H(u0,u1,v, hw, cham, dep, wear) \
	{ { (u0),(u1),(v),(hw) }, { (cham),(dep),(wear),0.0f }, { BSP_CAD_OP_SEAM_H,-1.0f,-1.0f,-1.0f } }
#define CAD_SEAM_V(v0,v1,u, hw, cham, dep, wear) \
	{ { (v0),(v1),(u),(hw) }, { (cham),(dep),(wear),0.0f }, { BSP_CAD_OP_SEAM_V,-1.0f,-1.0f,-1.0f } }
#define CAD_BOLT(u,v, ru,rv, style, ang, dep) \
	{ { (u),(v),(ru),(rv) }, { (float)(style),(ang),(dep),0.0f }, { BSP_CAD_OP_BOLT,-1.0f,-1.0f,-1.0f } }
#define CAD_LOUVER(u0,v0,u1,v1, slats, fw, dep, mat) \
	{ { (u0),(v0),(u1),(v1) }, { (float)(slats),(fw),(dep),(float)(mat) }, { BSP_CAD_OP_LOUVER_BOX,-1.0f,-1.0f,-1.0f } }
#define CAD_STRIPE(u0,v0,u1,v1, r,g,b, wear) \
	{ { (u0),(v0),(u1),(v1) }, { (r),(g),(b),(wear) }, { BSP_CAD_OP_STRIPE_RECT,-1.0f,-1.0f,-1.0f } }
#define CAD_SEAM_SEG(u0,v0,u1,v1, hw,cham,dep,wear) \
	{ { (u0),(v0),(u1),(v1) }, { (hw),(cham),(dep),(wear) }, { BSP_CAD_OP_SEAM_SEG,-1.0f,-1.0f,-1.0f } }
#define CAD_GREEBLE(u0,v0,u1,v1, gu,gv,dep,seed) \
	{ { (u0),(v0),(u1),(v1) }, { (gu),(gv),(dep),(seed) }, { BSP_CAD_OP_GREEBLE_GRID,-1.0f,-1.0f,-1.0f } }

/* ---------- Profile 0: levels/a10/shaders/steel light (128^2 -> 1024^2) ----------
 * Clean cold-rolled military battleship-grey steel plate (32.5% of a10 interior).
 * Replaces 128x128 DXT1 pixel blocks with crisp directional brushed steel + subtle mill sheen. */
static const struct bsp_cad_op bsp_cad_ops_unsc_steel_light[] = {
	/* Subtle architectural expansion seam & chamfered flange along tile edge */
	CAD_SEAM_H(0.0f, 1.0f, 0.0f, 0.0035f, 0.010f, 0.25f, 0.35f),
};

/* ---------- Profile 1: levels/a10/shaders/steel (128^2 -> 1024^2) ----------
 * Dark structural forged gunmetal steel used on corridor ribs, beams, and ceiling lamp housings. */
static const struct bsp_cad_op bsp_cad_ops_unsc_steel[] = {
	CAD_SEAM_H(0.0f, 1.0f, 0.0f, 0.0030f, 0.009f, 0.22f, 0.40f),
};

/* ---------- Profile 2: levels/a10/shaders/panel scuff (256^2 -> 2048^2) ----------
 * Hero Pillar of Autumn sloped ceiling & bulkhead steel panel (26.2% of a10 interior).
 * Measured directly from assets/maps/a10.map:
 *   - Square coated steel panel with dark perimeter shadow gap at u=0/1, v=0/1
 *   - Chamfered bare-steel edge wear lip along all 4 panel borders
 *   - 4 corner countersunk slotted screws at (0.021, 0.021), (0.979, 0.021),
 *     (0.021, 0.979), (0.979, 0.979), radius 0.0145! */
static const struct bsp_cad_op bsp_cad_ops_unsc_panel_scuff[] = {
	/* Main painted steel interior plate */
	CAD_ZONE(0.012f, 0.012f, 0.988f, 0.988f, BSP_CAD_MAT_DECK_COAT, 0.04f, 0.022f, 0.17f, 0.405f, 0.419f, 0.428f),
	/* Perimeter crisp dark shadow seam (wrapping cleanly at u=0 and v=0) */
	CAD_SEAM_H(0.0f, 1.0f, 0.000f, 0.0028f, 0.011f, 0.28f, 0.22f),
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0028f, 0.011f, 0.28f, 0.22f),
	/* 4 corner countersunk machined slotted screws (exact retail proportion!) */
	CAD_BOLT(0.018f, 0.018f, 0.0112f, 0.0112f, 0,  0.78f, 0.225f),
	CAD_BOLT(0.982f, 0.018f, 0.0112f, 0.0112f, 0, -0.52f, 0.225f),
	CAD_BOLT(0.018f, 0.982f, 0.0112f, 0.0112f, 0,  0.35f, 0.225f),
	CAD_BOLT(0.982f, 0.982f, 0.0112f, 0.0112f, 0, -0.88f, 0.225f),
};

/* ---------- Profile 4: levels/a10/shaders/tech rack plate (256^2 -> 2048^2) ----------
 * Hero Pillar of Autumn dark forged gunmetal sloped ceiling & equipment rack plate.
 * Measured directly from assets/maps/a10.map tech_rack_plate_grid.png:
 *   - Deep charcoal forged gunmetal steel plate with crisp dark perimeter shadow seam
 *   - Chamfered bare-steel edge wear lip + 4 corner countersunk machined hex/slotted bolts! */
static const struct bsp_cad_op bsp_cad_ops_unsc_tech_rack_plate[] = {
	CAD_ZONE(0.012f, 0.012f, 0.988f, 0.988f, BSP_CAD_MAT_FORGED_GUNMETAL, 0.04f, 0.022f, 0.78f, 0.22f, 0.23f, 0.24f),
	CAD_SEAM_H(0.0f, 1.0f, 0.000f, 0.0060f, 0.022f, 0.80f, 0.82f),
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0060f, 0.022f, 0.80f, 0.82f),
	CAD_BOLT(0.019f, 0.019f, 0.0115f, 0.0115f, 1,  0.00f, 0.65f),
	CAD_BOLT(0.981f, 0.019f, 0.0115f, 0.0115f, 1,  0.52f, 0.65f),
	CAD_BOLT(0.019f, 0.981f, 0.0115f, 0.0115f, 1,  0.26f, 0.65f),
	CAD_BOLT(0.981f, 0.981f, 0.0115f, 0.0115f, 1,  0.78f, 0.65f),
};

/* ---------- Profile 3: levels/a10/shaders/panel strip (1024x256 -> 2048x512) ----------
 * Hero 6-band UNSC trim sheet (left riveted column, wall pillars, vents, dark ceiling trim).
 * Measured directly from assets/maps/a10.map panel_strip_grid.png (4:1 aspect -> rad_v = 4*rad_u):
 *   Band 1 (u=0.000..0.125): narrow warm beige enamel bulkhead panel + 4 corner slotted screws
 *   Band 2 (u=0.125..0.500): wide warm beige enamel bulkhead panel + 4 corner slotted screws
 *   Band 3 (u=0.500..0.625): 5-stacked riveted beige column plates (v=0..0.2..0.4..0.6..0.8..1.0)
 *   Band 4 (u=0.625..0.715): 5-bay recessed steel ventilation louver grates + side bolts
 *   Band 5 (u=0.715..0.875): 2-bay dark brushed steel structural trim + mid flange + rivets
 *   Band 6 (u=0.875..1.000): heavy dark gunmetal structural beam + yellow painted accent band */
static const struct bsp_cad_op bsp_cad_ops_unsc_panel_strip[] = {
	/* Band 1 & 2: warm cream/beige satin enamel corridor panels */
	CAD_ZONE(0.002f, 0.012f, 0.123f, 0.988f, BSP_CAD_MAT_WALL_COAT, 0.03f, 0.014f, 0.50f, 0.64f, 0.61f, 0.54f),
	CAD_ZONE(0.127f, 0.012f, 0.498f, 0.988f, BSP_CAD_MAT_WALL_COAT, 0.03f, 0.014f, 0.52f, 0.65f, 0.62f, 0.55f),
	/* Band 3: 5 stacked riveted column plates (exact left column of 22.04.22!) */
	CAD_ZONE(0.502f, 0.008f, 0.623f, 0.192f, BSP_CAD_MAT_WALL_COAT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.208f, 0.623f, 0.392f, BSP_CAD_MAT_WALL_COAT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.408f, 0.623f, 0.592f, BSP_CAD_MAT_WALL_COAT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.608f, 0.623f, 0.792f, BSP_CAD_MAT_WALL_COAT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.808f, 0.623f, 0.992f, BSP_CAD_MAT_WALL_COAT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	/* Band 4: 5-bay brushed steel ventilation grate strip */
	CAD_ZONE(0.626f, 0.005f, 0.714f, 0.995f, BSP_CAD_MAT_ROLLED_STEEL, 0.02f, 0.010f, 0.45f, 0.42f, 0.43f, 0.44f),
	/* Slot bounds in source texels, repeated vertically at nine texels. */
	{ { 657.f/1024.f, 5.f/256.f, 710.f/1024.f, 10.f/256.f }, { -5.f, 9.f/256.f, .0045f, .32f }, { 10.f, -1.f, -1.f, -1.f } },
	{ { 657.f/1024.f, 56.f/256.f, 710.f/1024.f, 61.f/256.f }, { -5.f, 9.f/256.f, .0045f, .32f }, { 10.f, -1.f, -1.f, -1.f } },
	{ { 657.f/1024.f, 107.f/256.f, 710.f/1024.f, 112.f/256.f }, { -5.f, 9.f/256.f, .0045f, .32f }, { 10.f, -1.f, -1.f, -1.f } },
	{ { 657.f/1024.f, 158.f/256.f, 710.f/1024.f, 163.f/256.f }, { -5.f, 9.f/256.f, .0045f, .32f }, { 10.f, -1.f, -1.f, -1.f } },
	{ { 657.f/1024.f, 209.f/256.f, 710.f/1024.f, 214.f/256.f }, { -5.f, 9.f/256.f, .0045f, .32f }, { 10.f, -1.f, -1.f, -1.f } },
	/* One recessed inspection strip with an unbroken center and shallow flange. */
	CAD_ZONE(.720f,.002f,.857f,.998f, BSP_CAD_MAT_DECK_COAT, .018f,.012f,.32f, .461f,.462f,.47f),
	CAD_ZONE(.731f,.038f,.846f,.962f, BSP_CAD_MAT_FRAME_COAT,-.010f,.009f,.12f, .420f,.429f,.44f),
	CAD_ZONE(.872f,.000f,.899f,1.00f, BSP_CAD_MAT_DECK_COAT,.014f,.009f,.31f, .430f,.439f,.449f),
	/* Band 6: heavy dark gunmetal beam + yellow safety stripe */
	CAD_ZONE(0.900f, 0.000f, 0.998f, 1.000f, BSP_CAD_MAT_FORGED_GUNMETAL, 0.02f, 0.010f, 0.45f, 0.26f, 0.26f, 0.26f),
	CAD_STRIPE(0.900f, 0.458f, 0.998f, 0.542f, 0.88f, 0.74f, 0.08f, 0.45f),

	/* Major vertical band divider seams */
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0011f, 0.0025f, 0.35f, 0.39f),
	CAD_SEAM_V(0.0f, 1.0f, 0.125f, 0.0011f, 0.0025f, 0.35f, 0.39f),
	CAD_SEAM_V(0.0f, 1.0f, 0.500f, 0.0011f, 0.0025f, 0.35f, 0.39f),
	CAD_SEAM_V(0.0f, 1.0f, 0.625f, 0.0011f, 0.0025f, 0.35f, 0.39f),
	CAD_SEAM_V(0.0f, 1.0f, 0.715f, 0.0011f, 0.0025f, 0.35f, 0.39f),
	CAD_SEAM_V(0.0f, 1.0f, 0.862f, 0.0011f, 0.0025f, 0.35f, 0.39f),

	/* Horizontal plate seams: top/bottom across bands 1..5, 5-plate stack in band 3, mid flange in band 5 */
	CAD_SEAM_H(0.000f, 0.875f, 0.000f, 0.0040f, 0.0090f, 0.35f, 0.39f),
	CAD_SEAM_H(0.500f, 0.625f, 0.200f, 0.0040f, 0.0090f, 0.35f, 0.39f),
	CAD_SEAM_H(0.500f, 0.625f, 0.400f, 0.0040f, 0.0090f, 0.35f, 0.39f),
	CAD_SEAM_H(0.500f, 0.625f, 0.600f, 0.0040f, 0.0090f, 0.35f, 0.39f),
	CAD_SEAM_H(0.500f, 0.625f, 0.800f, 0.0040f, 0.0090f, 0.35f, 0.39f),
	CAD_SEAM_H(0.721f, 0.855f, 0.500f, 0.0015f, 0.004f, 0.055f, 0.08f),

	/* Corner slotted screws on Bands 1 & 2 (rad_u=0.0042, rad_v=0.0168 for circular 4:1 screws!) */
	CAD_BOLT(0.009f, 0.028f, 0.0040f, 0.0160f, 0,  0.40f, 0.225f),
	CAD_BOLT(0.118f, 0.028f, 0.0040f, 0.0160f, 0, -0.60f, 0.225f),
	CAD_BOLT(0.009f, 0.972f, 0.0040f, 0.0160f, 0,  1.10f, 0.225f),
	CAD_BOLT(0.118f, 0.972f, 0.0040f, 0.0160f, 0, -0.20f, 0.225f),
	CAD_BOLT(0.135f, 0.028f, 0.0040f, 0.0160f, 0, -0.45f, 0.225f),
	CAD_BOLT(0.491f, 0.028f, 0.0040f, 0.0160f, 0,  0.85f, 0.225f),
	CAD_BOLT(0.135f, 0.972f, 0.0040f, 0.0160f, 0,  0.25f, 0.225f),
	CAD_BOLT(0.491f, 0.972f, 0.0040f, 0.0160f, 0, -0.95f, 0.225f),

	/* 20 crisp slotted screws across the 5 stacked plates of Band 3 (far-left riveted column!) */
	CAD_BOLT(0.510f, 0.032f, 0.0038f, 0.0152f, 0,  0.55f, 0.225f),
	CAD_BOLT(0.614f, 0.032f, 0.0038f, 0.0152f, 0, -0.40f, 0.225f),
	CAD_BOLT(0.510f, 0.168f, 0.0038f, 0.0152f, 0, -0.80f, 0.225f),
	CAD_BOLT(0.614f, 0.168f, 0.0038f, 0.0152f, 0,  0.25f, 0.225f),
	CAD_BOLT(0.510f, 0.232f, 0.0038f, 0.0152f, 0,  1.20f, 0.225f),
	CAD_BOLT(0.614f, 0.232f, 0.0038f, 0.0152f, 0, -0.15f, 0.225f),
	CAD_BOLT(0.510f, 0.368f, 0.0038f, 0.0152f, 0,  0.65f, 0.225f),
	CAD_BOLT(0.614f, 0.368f, 0.0038f, 0.0152f, 0, -0.90f, 0.225f),
	CAD_BOLT(0.510f, 0.432f, 0.0038f, 0.0152f, 0, -0.35f, 0.225f),
	CAD_BOLT(0.614f, 0.432f, 0.0038f, 0.0152f, 0,  0.95f, 0.225f),
	CAD_BOLT(0.510f, 0.568f, 0.0038f, 0.0152f, 0,  0.15f, 0.225f),
	CAD_BOLT(0.614f, 0.568f, 0.0038f, 0.0152f, 0, -0.70f, 0.225f),
	CAD_BOLT(0.510f, 0.632f, 0.0038f, 0.0152f, 0,  0.80f, 0.225f),
	CAD_BOLT(0.614f, 0.632f, 0.0038f, 0.0152f, 0, -0.50f, 0.225f),
	CAD_BOLT(0.510f, 0.768f, 0.0038f, 0.0152f, 0, -1.05f, 0.225f),
	CAD_BOLT(0.614f, 0.768f, 0.0038f, 0.0152f, 0,  0.45f, 0.225f),
	CAD_BOLT(0.510f, 0.832f, 0.0038f, 0.0152f, 0,  0.30f, 0.225f),
	CAD_BOLT(0.614f, 0.832f, 0.0038f, 0.0152f, 0, -0.85f, 0.225f),
	CAD_BOLT(0.510f, 0.968f, 0.0038f, 0.0152f, 0, -0.25f, 0.225f),
	CAD_BOLT(0.614f, 0.968f, 0.0038f, 0.0152f, 0,  1.05f, 0.225f),

	/* Narrow tabs on both sides of the inspection strip. */
	CAD_BOLT(0.7230f, 0.0240f, .0025f, .0100f, 0, -0.76f, .15f),
	CAD_BOLT(0.7230f, 0.4670f, .0025f, .0100f, 0, -0.38f, .15f),
	CAD_BOLT(0.7230f, 0.5340f, .0025f, .0100f, 0, 0.00f, .15f),
	CAD_BOLT(0.7230f, 0.9760f, .0025f, .0100f, 0, 0.38f, .15f),
	CAD_BOLT(0.8540f, 0.0240f, .0025f, .0100f, 0, -0.76f, .15f),
	CAD_BOLT(0.8540f, 0.4670f, .0025f, .0100f, 0, -0.38f, .15f),
	CAD_BOLT(0.8540f, 0.5340f, .0025f, .0100f, 0, 0.00f, .15f),
	CAD_BOLT(0.8540f, 0.9760f, .0025f, .0100f, 0, 0.38f, .15f),
};

/* ---------- Profile 5: levels/a10/shaders/panel generic (512^2 -> 2048^2) ----------
 * Hero Pillar of Autumn warm beige/cream modular corridor bulkhead wall.
 * Measured directly from assets/maps/a10.map panel_generic_grid.png:
 *   - Clean square satin-matte warm cream powder-coat wall panel
 *   - Crisp dark recessed perimeter shadow seam at u=0/1, v=0/1 with subtle edge chips
 *   - 4 corner countersunk slotted screws at (0.015, 0.015), (0.985, 0.015),
 *     (0.015, 0.985), (0.985, 0.985), radius 0.0105! */
static const struct bsp_cad_op bsp_cad_ops_unsc_panel_generic[] = {
	CAD_ZONE(0.010f, 0.010f, 0.990f, 0.990f, BSP_CAD_MAT_WALL_COAT, 0.03f, 0.018f, 0.48f, 0.65f, 0.62f, 0.55f),
	CAD_SEAM_H(0.0f, 1.0f, 0.000f, 0.0035f, 0.012f, 0.39f, 0.40f),
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0035f, 0.012f, 0.39f, 0.40f),
	CAD_BOLT(0.015f, 0.015f, 0.0105f, 0.0105f, 0,  0.00f, 0.225f),
	CAD_BOLT(0.985f, 0.015f, 0.0105f, 0.0105f, 0,  0.65f, 0.225f),
	CAD_BOLT(0.015f, 0.985f, 0.0105f, 0.0105f, 0, -0.40f, 0.225f),
	CAD_BOLT(0.985f, 0.985f, 0.0105f, 0.0105f, 0,  1.15f, 0.225f),
};

/* ---------- Profile 7: levels/a10/shaders/panels airlock (1024x256 -> 2048x512) ----------
 * Hero 6-band UNSC airlock trim sheet (identical CAD layout to panel_strip, with crisp
 * off-white satin enamel bulkheads and a red airlock hazard stripe in Band 6). */
static const struct bsp_cad_op bsp_cad_ops_unsc_panels_airlock[] = {
	CAD_ZONE(0.002f, 0.012f, 0.123f, 0.988f, BSP_CAD_MAT_ENAMEL_PAINT, 0.03f, 0.014f, 0.50f, 0.76f, 0.77f, 0.77f),
	CAD_ZONE(0.127f, 0.012f, 0.498f, 0.988f, BSP_CAD_MAT_ENAMEL_PAINT, 0.03f, 0.014f, 0.52f, 0.77f, 0.78f, 0.78f),
	CAD_ZONE(0.502f, 0.008f, 0.623f, 0.192f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.75f, 0.76f, 0.76f),
	CAD_ZONE(0.502f, 0.208f, 0.623f, 0.392f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.75f, 0.76f, 0.76f),
	CAD_ZONE(0.502f, 0.408f, 0.623f, 0.592f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.75f, 0.76f, 0.76f),
	CAD_ZONE(0.502f, 0.608f, 0.623f, 0.792f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.75f, 0.76f, 0.76f),
	CAD_ZONE(0.502f, 0.808f, 0.623f, 0.992f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.75f, 0.76f, 0.76f),
	CAD_ZONE(0.626f, 0.005f, 0.714f, 0.995f, BSP_CAD_MAT_ROLLED_STEEL, 0.02f, 0.010f, 0.45f, 0.44f, 0.45f, 0.46f),
	CAD_LOUVER(0.639f, 0.024f, 0.696f, 0.176f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.224f, 0.696f, 0.376f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.424f, 0.696f, 0.576f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.624f, 0.696f, 0.776f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.824f, 0.696f, 0.976f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_ZONE(0.716f, 0.008f, 0.873f, 0.492f, BSP_CAD_MAT_ROLLED_STEEL, 0.04f, 0.016f, 0.62f, 0.45f, 0.46f, 0.47f),
	CAD_ZONE(0.716f, 0.508f, 0.873f, 0.992f, BSP_CAD_MAT_ROLLED_STEEL, 0.04f, 0.016f, 0.62f, 0.45f, 0.46f, 0.47f),
	CAD_ZONE(0.876f, 0.000f, 0.998f, 1.000f, BSP_CAD_MAT_FORGED_GUNMETAL, 0.02f, 0.010f, 0.45f, 0.26f, 0.26f, 0.27f),
	CAD_STRIPE(0.900f, 0.458f, 0.998f, 0.542f, 0.84f, 0.08f, 0.06f, 0.45f),

	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0022f, 0.008f, 0.80f, 0.65f),
	CAD_SEAM_V(0.0f, 1.0f, 0.125f, 0.0022f, 0.008f, 0.82f, 0.65f),
	CAD_SEAM_V(0.0f, 1.0f, 0.500f, 0.0024f, 0.008f, 0.85f, 0.70f),
	CAD_SEAM_V(0.0f, 1.0f, 0.625f, 0.0024f, 0.008f, 0.85f, 0.65f),
	CAD_SEAM_V(0.0f, 1.0f, 0.715f, 0.0022f, 0.008f, 0.80f, 0.60f),
	CAD_SEAM_V(0.0f, 1.0f, 0.875f, 0.0024f, 0.008f, 0.82f, 0.60f),

	CAD_SEAM_H(0.000f, 0.875f, 0.000f, 0.0080f, 0.022f, 0.80f, 0.62f),
	CAD_SEAM_H(0.500f, 0.625f, 0.200f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.500f, 0.625f, 0.400f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.500f, 0.625f, 0.600f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.500f, 0.625f, 0.800f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.715f, 0.875f, 0.500f, 0.0100f, 0.028f, 0.82f, 0.70f),

	CAD_BOLT(0.009f, 0.028f, 0.0040f, 0.0160f, 0,  0.40f, 0.65f),
	CAD_BOLT(0.118f, 0.028f, 0.0040f, 0.0160f, 0, -0.60f, 0.65f),
	CAD_BOLT(0.009f, 0.972f, 0.0040f, 0.0160f, 0,  1.10f, 0.65f),
	CAD_BOLT(0.118f, 0.972f, 0.0040f, 0.0160f, 0, -0.20f, 0.65f),
	CAD_BOLT(0.135f, 0.028f, 0.0040f, 0.0160f, 0, -0.45f, 0.65f),
	CAD_BOLT(0.491f, 0.028f, 0.0040f, 0.0160f, 0,  0.85f, 0.65f),
	CAD_BOLT(0.135f, 0.972f, 0.0040f, 0.0160f, 0,  0.25f, 0.65f),
	CAD_BOLT(0.491f, 0.972f, 0.0040f, 0.0160f, 0, -0.95f, 0.65f),

	CAD_BOLT(0.510f, 0.032f, 0.0038f, 0.0152f, 0,  0.55f, 0.70f),
	CAD_BOLT(0.614f, 0.032f, 0.0038f, 0.0152f, 0, -0.40f, 0.70f),
	CAD_BOLT(0.510f, 0.168f, 0.0038f, 0.0152f, 0, -0.80f, 0.70f),
	CAD_BOLT(0.614f, 0.168f, 0.0038f, 0.0152f, 0,  0.25f, 0.70f),
	CAD_BOLT(0.510f, 0.232f, 0.0038f, 0.0152f, 0,  1.20f, 0.70f),
	CAD_BOLT(0.614f, 0.232f, 0.0038f, 0.0152f, 0, -0.15f, 0.70f),
	CAD_BOLT(0.510f, 0.368f, 0.0038f, 0.0152f, 0,  0.65f, 0.70f),
	CAD_BOLT(0.614f, 0.368f, 0.0038f, 0.0152f, 0, -0.90f, 0.70f),
	CAD_BOLT(0.510f, 0.432f, 0.0038f, 0.0152f, 0, -0.35f, 0.70f),
	CAD_BOLT(0.614f, 0.432f, 0.0038f, 0.0152f, 0,  0.95f, 0.70f),
	CAD_BOLT(0.510f, 0.568f, 0.0038f, 0.0152f, 0,  0.15f, 0.70f),
	CAD_BOLT(0.614f, 0.568f, 0.0038f, 0.0152f, 0, -0.70f, 0.70f),
	CAD_BOLT(0.510f, 0.632f, 0.0038f, 0.0152f, 0,  0.80f, 0.70f),
	CAD_BOLT(0.614f, 0.632f, 0.0038f, 0.0152f, 0, -0.50f, 0.70f),
	CAD_BOLT(0.510f, 0.768f, 0.0038f, 0.0152f, 0, -1.05f, 0.70f),
	CAD_BOLT(0.614f, 0.768f, 0.0038f, 0.0152f, 0,  0.45f, 0.70f),
	CAD_BOLT(0.510f, 0.832f, 0.0038f, 0.0152f, 0,  0.30f, 0.70f),
	CAD_BOLT(0.614f, 0.832f, 0.0038f, 0.0152f, 0, -0.85f, 0.70f),
	CAD_BOLT(0.510f, 0.968f, 0.0038f, 0.0152f, 0, -0.25f, 0.70f),
	CAD_BOLT(0.614f, 0.968f, 0.0038f, 0.0152f, 0,  1.05f, 0.70f),

	CAD_BOLT(0.724f, 0.034f, 0.0044f, 0.0176f, 1,  0.00f, 0.60f),
	CAD_BOLT(0.857f, 0.034f, 0.0044f, 0.0176f, 1,  0.52f, 0.60f),
	CAD_BOLT(0.724f, 0.466f, 0.0044f, 0.0176f, 1,  0.26f, 0.60f),
	CAD_BOLT(0.857f, 0.466f, 0.0044f, 0.0176f, 1,  0.78f, 0.60f),
	CAD_BOLT(0.724f, 0.534f, 0.0044f, 0.0176f, 1,  0.15f, 0.60f),
	CAD_BOLT(0.857f, 0.534f, 0.0044f, 0.0176f, 1,  0.60f, 0.60f),
	CAD_BOLT(0.724f, 0.966f, 0.0044f, 0.0176f, 1,  0.40f, 0.60f),
	CAD_BOLT(0.857f, 0.966f, 0.0044f, 0.0176f, 1,  0.00f, 0.60f),
};

/* ---------- Profile 9: levels/d40/shaders/large lt steel (512^2 -> 2048^2) ----------
 * Hero Pillar of Autumn & Maw interlocking diagonal-seam battleship hull armor plates.
 * Measured directly from assets/maps/a10.map large_lt_steel_grid.png using CAD_SEAM_SEG! */
static const struct bsp_cad_op bsp_cad_ops_unsc_large_lt_steel[] = {
	CAD_SEAM_H(0.0f, 1.0f, 0.000f, 0.0045f, 0.016f, 0.72f, 0.72f),
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0045f, 0.016f, 0.72f, 0.72f),
	CAD_SEAM_SEG(0.000f, 0.000f, 0.232f, 0.272f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_SEAM_SEG(0.232f, 0.272f, 0.568f, 0.272f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_SEAM_SEG(0.568f, 0.272f, 0.725f, 0.060f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_SEAM_SEG(0.725f, 0.060f, 1.000f, 0.060f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_SEAM_SEG(0.568f, 0.272f, 0.568f, 0.460f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_SEAM_SEG(0.000f, 1.000f, 0.568f, 0.460f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_SEAM_SEG(0.568f, 0.460f, 0.725f, 0.676f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_SEAM_SEG(0.725f, 0.676f, 1.000f, 0.676f, 0.0045f, 0.016f, 0.78f, 0.78f),
	CAD_BOLT(0.014f, 0.030f, 0.0075f, 0.0075f, 0,  0.40f, 0.65f),
	CAD_BOLT(0.986f, 0.044f, 0.0075f, 0.0075f, 0, -0.50f, 0.65f),
	CAD_BOLT(0.986f, 0.076f, 0.0075f, 0.0075f, 0,  0.80f, 0.65f),
	CAD_BOLT(0.238f, 0.258f, 0.0075f, 0.0075f, 0, -0.25f, 0.65f),
	CAD_BOLT(0.238f, 0.286f, 0.0075f, 0.0075f, 0,  1.10f, 0.65f),
	CAD_BOLT(0.556f, 0.286f, 0.0075f, 0.0075f, 0, -0.75f, 0.65f),
	CAD_BOLT(0.580f, 0.282f, 0.0075f, 0.0075f, 0,  0.30f, 0.65f),
	CAD_BOLT(0.556f, 0.452f, 0.0075f, 0.0075f, 0, -0.90f, 0.65f),
	CAD_BOLT(0.582f, 0.456f, 0.0075f, 0.0075f, 0,  0.65f, 0.65f),
	CAD_BOLT(0.734f, 0.660f, 0.0075f, 0.0075f, 0, -0.40f, 0.65f),
	CAD_BOLT(0.986f, 0.662f, 0.0075f, 0.0075f, 0,  0.95f, 0.65f),
	CAD_BOLT(0.014f, 0.972f, 0.0075f, 0.0075f, 0, -0.15f, 0.65f),
};

/* ============================================================================
 * WAVE 12A · REMAINING UNSC PILLAR OF AUTUMN CAD-TILE RECIPES (Profiles 6 & 8)
 * Authored & verified by Astra (build/handoff/wave12/A/recipes.inc)
 * ============================================================================ */

/* levels/a10/bitmaps/detail strips */
static const struct bsp_cad_op astra_12_8[] = {
    { { 0.f, 0.f, 0.15234375f, 1.f }, { 6.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.044f, 0.044f, 0.04f } },
    { { 0.f, 0.f, 0.05078125f, 1.f }, { 10.f, 5.f, -0.26171875f, 0.5f }, { 9.f, 0.98f, 0.878f, 0.025f } },
    { { 0.05078125f, 0.f, 0.150390625f, 1.f }, { 10.f, 5.f, -0.49609375f, 0.44f }, { 9.f, 0.98f, 0.878f, 0.025f } },
    { { 0.15234375f, 0.f, 0.30078125f, 1.f }, { 2.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.58f, 0.57f, 0.57f } },
    { { 0.1737304688f, 0.01171875f, 0.1758789062f, 0.0390625f }, { -17.f, 0.05859375f, 0.0024f, 0.2f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.2235351563f, 0.01171875f, 0.2256835937f, 0.0390625f }, { -17.f, 0.05859375f, 0.0024f, 0.2f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.2723632812f, 0.01171875f, 0.2745117188f, 0.0390625f }, { -17.f, 0.05859375f, 0.0024f, 0.2f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.30078125f, 0.f, 0.400390625f, 1.f }, { 6.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.66f, 0.644f, 0.64f } },
    { { 0.302734375f, 0.f, 0.3984375f, 1.f }, { 10.f, 5.f, 0.27734375f, 0.44f }, { 9.f, 0.64f, 0.035f, 0.028f } },
    { { 0.45703125f, 0.f, 0.947265625f, 1.f }, { 2.f, 0.048f, 0.0078125f, 0.65f }, { 1.f, 0.555f, 0.072f, 0.058f } },
    { { 0.f, 1.f, 0.05078125f, 0.001328125f }, { 0.00283203125f, 0.25f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.15234375f, 0.001328125f }, { 0.00283203125f, 0.25f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.30078125f, 0.001328125f }, { 0.00283203125f, 0.25f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.400390625f, 0.001328125f }, { 0.00283203125f, 0.25f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.45703125f, 0.001328125f }, { 0.00283203125f, 0.25f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.947265625f, 0.001328125f }, { 0.00283203125f, 0.25f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.99609375f, 0.001328125f }, { 0.00283203125f, 0.25f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.0078125f, 0.02734375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.0078125f, 0.5078125f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.0078125f, 0.9609375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.13671875f, 0.02734375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.13671875f, 0.5078125f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.13671875f, 0.9609375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.416015625f, 0.02734375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.416015625f, 0.5078125f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.416015625f, 0.9609375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.98046875f, 0.02734375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.98046875f, 0.5078125f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.98046875f, 0.9609375f, 0.0064453125f, 0.012890625f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
};
/* levels/a10/bitmaps/alpha test */
static const struct bsp_cad_op astra_12_6[] = {
    { { 0.3994140625f, 0.f, 0.59765625f, 1.f }, { 2.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.59f, 0.558f, 0.49f } },
    { { 0.59765625f, 0.f, 0.693359375f, 1.f }, { 0.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.52f, 0.505f, 0.533f } },
    { { 0.6953125f, 0.f, 0.79296875f, 1.f }, { 5.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.31f, 0.3f, 0.325f } },
    { { 0.7978515625f, 0.f, 1.f, 1.f }, { 0.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.45f, 0.44f, 0.445f } },
    { { 0.f, 1.f, 0.f, 0.00078125f }, { 0.001416015625f, 0.26f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.2001953125f, 0.00078125f }, { 0.001416015625f, 0.26f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.3994140625f, 0.00078125f }, { 0.001416015625f, 0.26f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.59765625f, 0.00078125f }, { 0.001416015625f, 0.26f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.693359375f, 0.00078125f }, { 0.001416015625f, 0.26f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.7958984375f, 0.00078125f }, { 0.001416015625f, 0.26f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.0234375f, 0.06640625f, 0.0263671875f, 0.18359375f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.0234375f, 0.22265625f, 0.0263671875f, 0.3828125f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.0234375f, 0.41796875f, 0.0263671875f, 0.58203125f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.0234375f, 0.62109375f, 0.0263671875f, 0.77734375f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.0234375f, 0.81640625f, 0.0263671875f, 0.93359375f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.2177734375f, 0.06640625f, 0.220703125f, 0.18359375f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.2177734375f, 0.22265625f, 0.220703125f, 0.3828125f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.2177734375f, 0.41796875f, 0.220703125f, 0.58203125f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.2177734375f, 0.62109375f, 0.220703125f, 0.77734375f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.2177734375f, 0.81640625f, 0.220703125f, 0.93359375f }, { 17.f, 0.009765625f, 0.00359375f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.400390625f, 0.5966796875f, 0.19921875f, 0.0017578125f }, { 0.003125f, 0.17f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.400390625f, 0.5966796875f, 0.40234375f, 0.0017578125f }, { 0.003125f, 0.17f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.400390625f, 0.5966796875f, 0.6015625f, 0.0017578125f }, { 0.003125f, 0.17f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.400390625f, 0.5966796875f, 0.80078125f, 0.0017578125f }, { 0.003125f, 0.17f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.005859375f, 0.0234375f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.005859375f, 0.97265625f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.193359375f, 0.0234375f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.193359375f, 0.97265625f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.2080078125f, 0.0234375f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.2080078125f, 0.97265625f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.3916015625f, 0.0234375f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.3916015625f, 0.97265625f, 0.002685546875f, 0.0107421875f }, { 2.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.4052734375f, 0.0234375f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.4052734375f, 0.375f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.4052734375f, 0.62890625f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.4052734375f, 0.97265625f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.5908203125f, 0.0234375f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.5908203125f, 0.375f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.5908203125f, 0.62890625f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
    { { 0.5908203125f, 0.97265625f, 0.0029296875f, 0.01171875f }, { 0.f, 0.f, 0.23f, 0.f }, { 4.f, -1.f, -1.f, -1.f } },
};

/* ============================================================================
 * WAVE 12B · FORERUNNER HERO ARCHITECTURAL CAD-TILE RECIPES (Profiles 10..19)
 * Authored & verified by Astra (build/handoff/wave12/B/recipes.inc)
 * ============================================================================ */

/* levels/b30/bitmaps/metal flat generic */
static const struct bsp_cad_op astra_12_10[] = {
    { { 0.f, 1.f, 0.640625f, 0.0005078125f }, { 0.00140625f, 0.055f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.625f, 0.0003515625f }, { 0.00125f, 0.035f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.65625f, 0.0005078125f }, { 0.00140625f, 0.05f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
};
/* levels/b30/bitmaps/metal plate floor */
static const struct bsp_cad_op astra_12_11[] = {
    { { 0.3828125f, 0.4375f, 0.7109375f, 0.5625f }, { 1.f, -0.021f, 0.004296875f, 0.32f }, { 1.f, 0.308f, 0.296f, 0.284f } },
    { { 0.f, 0.27734375f, 0.12890625f, 0.27734375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.12890625f, 0.27734375f, 0.20703125f, 0.359375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.20703125f, 0.359375f, 0.28515625f, 0.359375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.28515625f, 0.359375f, 0.36328125f, 0.4375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.36328125f, 0.4375f, 0.3828125f, 0.4375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.25f, 0.f, 0.25f, 0.1015625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.25f, 0.1015625f, 0.3203125f, 0.18359375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3203125f, 0.18359375f, 0.7109375f, 0.18359375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7109375f, 0.18359375f, 0.78125f, 0.1015625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.78125f, 0.1015625f, 0.78125f, 0.f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.75f, 0.1484375f, 0.87890625f, 0.27734375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.87890625f, 0.27734375f, 1.f, 0.27734375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.70703125f, 0.44140625f, 0.7734375f, 0.375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7734375f, 0.375f, 0.8984375f, 0.375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8984375f, 0.375f, 0.8984375f, 0.5f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.347265625f, 0.2109375f, 0.3546875f, 0.23828125f }, { 7.f, 0.0546875f, 0.0023828125f, 0.135f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.f, 0.72265625f, 0.12890625f, 0.72265625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.12890625f, 0.72265625f, 0.20703125f, 0.640625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.20703125f, 0.640625f, 0.28515625f, 0.640625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.28515625f, 0.640625f, 0.36328125f, 0.5625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.36328125f, 0.5625f, 0.3828125f, 0.5625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.25f, 1.f, 0.25f, 0.8984375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.25f, 0.8984375f, 0.3203125f, 0.81640625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3203125f, 0.81640625f, 0.7109375f, 0.81640625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7109375f, 0.81640625f, 0.78125f, 0.8984375f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.78125f, 0.8984375f, 0.78125f, 1.f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.75f, 0.8515625f, 0.87890625f, 0.72265625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.87890625f, 0.72265625f, 1.f, 0.72265625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.70703125f, 0.55859375f, 0.7734375f, 0.625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7734375f, 0.625f, 0.8984375f, 0.625f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8984375f, 0.625f, 0.8984375f, 0.5f }, { 0.0032421875f, 0.004296875f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.347265625f, 0.76171875f, 0.3546875f, 0.7890625f }, { 7.f, 0.0546875f, 0.0023828125f, 0.135f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.4296875f, 0.47265625f, 0.4375f, 0.53125f }, { 16.f, 0.015625f, 0.0025390625f, 0.26f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.25390625f, 0.71484375f, 0.3125f, 0.7734375f }, { 0.0033203125f, 0.0046875f, 0.18f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.20703125f, 0.359375f, 0.15625f, 0.41015625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.15625f, 0.41015625f, 0.15625f, 0.58984375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.15625f, 0.58984375f, 0.20703125f, 0.640625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1640625f, 0.4453125f, 0.21875f, 0.5546875f }, { 3.f, -0.024f, 0.0048828125f, 0.32f }, { 1.f, 0.348f, 0.349f, 0.355f } },
};
/* levels/b30/bitmaps/metal strips wide */
static const struct bsp_cad_op astra_12_12[] = {
    { { 0.2548828125f, 0.f, 0.5927734375f, 1.f }, { 3.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.45f, 0.449f, 0.434f } },
    { { 0.88671875f, 0.f, 0.9228515625f, 1.f }, { 1.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.301f, 0.3f, 0.289f } },
    { { 0.f, 1.f, 0.005859375f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.244140625f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.2548828125f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.5927734375f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.607421875f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.88671875f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.9228515625f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.9443359375f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.9638671875f, 0.00107421875f }, { 0.00146484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.005859375f, 0.244140625f, 0.5f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.2548828125f, 0.49609375f, 0.3291015625f, 0.17578125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3291015625f, 0.17578125f, 0.521484375f, 0.17578125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.521484375f, 0.17578125f, 0.5927734375f, 0.49609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.5927734375f, 0.49609375f, 0.521484375f, 0.82421875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.521484375f, 0.82421875f, 0.3291015625f, 0.82421875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3291015625f, 0.82421875f, 0.2548828125f, 0.49609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.68359375f, 0.37109375f, 0.705078125f, 0.296875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.705078125f, 0.296875f, 0.787109375f, 0.296875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.787109375f, 0.296875f, 0.8056640625f, 0.37109375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8056640625f, 0.37109375f, 0.8056640625f, 0.60546875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8056640625f, 0.60546875f, 0.78515625f, 0.68359375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.78515625f, 0.68359375f, 0.705078125f, 0.68359375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.705078125f, 0.68359375f, 0.68359375f, 0.60546875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.68359375f, 0.60546875f, 0.68359375f, 0.37109375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.607421875f, 0.28125f, 0.6376953125f, 0.72265625f }, { 14.f, 0.012f, 0.31f, 1.f }, { 5.f, -1.f, -1.f, -1.f } },
    { { 0.8564453125f, 0.28125f, 0.88671875f, 0.72265625f }, { 14.f, 0.012f, 0.31f, 1.f }, { 5.f, -1.f, -1.f, -1.f } },
    { { 0.6806640625f, 0.08203125f, 0.6982421875f, 0.15234375f }, { 0.0033203125f, 0.00546875f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.6806640625f, 0.84765625f, 0.6982421875f, 0.91796875f }, { 0.0033203125f, 0.00546875f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.7939453125f, 0.08203125f, 0.8115234375f, 0.15234375f }, { 0.0033203125f, 0.00546875f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.7939453125f, 0.84765625f, 0.8115234375f, 0.91796875f }, { 0.0033203125f, 0.00546875f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
};
/* levels/b30/bitmaps/metal strips narrow */
static const struct bsp_cad_op astra_12_13[] = {
    { { 0.189453125f, 0.f, 0.306640625f, 1.f }, { 1.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.34f, 0.347f, 0.355f } },
    { { 0.341796875f, 0.f, 0.484375f, 1.f }, { 3.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.445f, 0.444f, 0.444f } },
    { { 0.517578125f, 0.f, 0.87890625f, 1.f }, { 3.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.392f, 0.399f, 0.397f } },
    { { 0.f, 1.f, 0.01171875f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.189453125f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.208984375f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.291015625f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.306640625f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.341796875f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.484375f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.509765625f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.517578125f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.88671875f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.921875f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.947265625f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.970703125f, 0.001328125f }, { 0.001953125f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.189453125f, 0.078125f, 0.1328125f, 0.078125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1328125f, 0.078125f, 0.013671875f, 0.3125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.013671875f, 0.3125f, 0.013671875f, 0.67578125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.013671875f, 0.67578125f, 0.1328125f, 0.90234375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1328125f, 0.90234375f, 0.189453125f, 0.90234375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.01171875f, 0.390625f, 0.060546875f, 0.390625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.060546875f, 0.390625f, 0.0859375f, 0.44140625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.0859375f, 0.44140625f, 0.0859375f, 0.55859375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.0859375f, 0.55859375f, 0.060546875f, 0.609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.060546875f, 0.609375f, 0.01171875f, 0.609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2421875f, 0.18359375f, 0.2578125f, 0.21484375f }, { 0.0021484375f, 0.00328125f, 0.21f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.341796875f, 0.376953125f, 0.19921875f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.44921875f, 0.484375f, 0.19921875f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.2421875f, 0.3828125f, 0.2578125f, 0.4140625f }, { 0.0021484375f, 0.00328125f, 0.21f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.341796875f, 0.376953125f, 0.3984375f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.44921875f, 0.484375f, 0.3984375f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.2421875f, 0.58203125f, 0.2578125f, 0.61328125f }, { 0.0021484375f, 0.00328125f, 0.21f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.341796875f, 0.376953125f, 0.59765625f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.44921875f, 0.484375f, 0.59765625f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.2421875f, 0.78125f, 0.2578125f, 0.8125f }, { 0.0021484375f, 0.00328125f, 0.21f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.341796875f, 0.376953125f, 0.796875f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.44921875f, 0.484375f, 0.796875f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.021484375f, 0.22265625f, 0.041015625f, 0.26171875f }, { 0.00390625f, 0.0060546875f, 0.25f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.16015625f, 0.12109375f, 0.1796875f, 0.16015625f }, { 0.00390625f, 0.0060546875f, 0.25f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.16015625f, 0.84765625f, 0.1796875f, 0.88671875f }, { 0.00390625f, 0.0060546875f, 0.25f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
};
/* levels/b30/bitmaps/metal panels generic ext */
static const struct bsp_cad_op astra_12_14[] = {
    { { 0.02734375f, 0.01171875f, 0.33203125f, 0.177734375f }, { 17.f, 11.f, 0.215f, 3.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.21875f, 0.236328125f, 0.33203125f, 0.81640625f }, { 15.f, 12.f, 0.215f, 6.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.412109375f, 0.322265625f, 0.513671875f, 0.5f }, { 13.f, 20.f, 0.215f, 1.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.447265625f, 0.5f, 0.671875f, 0.81640625f }, { 16.f, 13.f, 0.215f, 5.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.671875f, 0.01171875f, 0.779296875f, 0.5f }, { 21.f, 17.f, 0.215f, 4.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.7421875f, 0.5f, 0.8359375f, 0.95703125f }, { 17.f, 11.f, 0.215f, 6.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.8359375f, 0.236328125f, 0.970703125f, 0.81640625f }, { 14.f, 16.f, 0.215f, 9.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.02734375f, 0.81640625f, 0.21875f, 0.81640625f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.21875f, 0.81640625f, 0.21875f, 0.8984375f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.21875f, 0.8984375f, 0.412109375f, 0.8984375f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.412109375f, 0.8984375f, 0.412109375f, 0.81640625f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.412109375f, 0.81640625f, 0.513671875f, 0.81640625f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.33203125f, 0.072265625f, 0.513671875f, 0.072265625f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.513671875f, 0.072265625f, 0.513671875f, 0.177734375f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.513671875f, 0.177734375f, 0.671875f, 0.177734375f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.779296875f, 0.236328125f, 0.89453125f, 0.236328125f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.89453125f, 0.236328125f, 0.89453125f, 0.5f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.89453125f, 0.5f, 0.970703125f, 0.5f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.970703125f, 0.5f, 0.970703125f, 0.95703125f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.970703125f, 0.95703125f, 0.8359375f, 0.95703125f }, { 0.0020703125f, 0.00283203125f, 0.258f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.009765625f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.02734375f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.33203125f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.412109375f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.447265625f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.513671875f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.671875f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.7421875f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.779296875f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.8359375f, 0.0009765625f }, { 0.00232421875f, 0.18f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.01171875f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.02734375f, 0.177734375f, 0.21875f, 0.177734375f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.21875f, 0.177734375f, 0.21875f, 0.236328125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.21875f, 0.236328125f, 0.33203125f, 0.236328125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.412109375f, 0.322265625f, 0.447265625f, 0.322265625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.447265625f, 0.322265625f, 0.447265625f, 0.5f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.447265625f, 0.5f, 0.671875f, 0.5f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.671875f, 0.81640625f, 0.7421875f, 0.81640625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7421875f, 0.81640625f, 0.7421875f, 0.5f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7421875f, 0.5f, 0.8359375f, 0.5f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
};
/* levels/c20/bitmaps/metal flat generic-copper */
static const struct bsp_cad_op astra_12_15[] = {
    { { 0.f, 1.f, 0.640625f, 0.0005078125f }, { 0.00140625f, 0.055f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.625f, 0.0003515625f }, { 0.00125f, 0.035f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.65625f, 0.0005078125f }, { 0.00140625f, 0.05f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
};
/* levels/b40/bitmaps/b40_unearthed */
static const struct bsp_cad_op astra_12_16[] = {
    { { 0.0234375f, 0.0078125f, 0.19140625f, 0.50390625f }, { 11.f, 19.f, 0.29f, 7.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.19140625f, 0.078125f, 0.390625f, 0.3125f }, { 15.f, 10.f, 0.29f, 9.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.390625f, 0.3125f, 0.734375f, 0.50390625f }, { 18.f, 11.f, 0.29f, 8.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.515625f, 0.0078125f, 0.78125f, 0.23828125f }, { 12.f, 18.f, 0.29f, 10.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.78125f, 0.0078125f, 0.96875f, 0.50390625f }, { 13.f, 16.f, 0.29f, 3.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.07421875f, 0.58203125f, 0.390625f, 0.81640625f }, { 16.f, 9.f, 0.29f, 1.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.421875f, 0.50390625f, 0.515625f, 0.81640625f }, { 13.f, 16.f, 0.29f, 2.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.734375f, 0.51953125f, 0.859375f, 0.94140625f }, { 17.f, 16.f, 0.29f, 4.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.2265625f, 0.81640625f, 0.734375f, 1.f }, { 14.f, 17.f, 0.29f, 6.f }, { 8.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.0234375f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.07421875f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.19140625f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.2265625f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.390625f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.421875f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.734375f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.78125f, 0.0018359375f }, { 0.003984375f, 0.22f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.0078125f, 0.001953125f }, { 0.00390625f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.50390625f, 0.001953125f }, { 0.00390625f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.51953125f, 0.001953125f }, { 0.00390625f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.07421875f, 0.078125f, 0.2265625f, 0.078125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2265625f, 0.078125f, 0.2265625f, 0.1640625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2265625f, 0.1640625f, 0.390625f, 0.1640625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.390625f, 0.1640625f, 0.390625f, 0.3125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.390625f, 0.3125f, 0.515625f, 0.3125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.515625f, 0.3125f, 0.515625f, 0.23828125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.515625f, 0.23828125f, 0.734375f, 0.23828125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.78125f, 0.3125f, 0.859375f, 0.3125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.859375f, 0.3125f, 0.859375f, 0.3984375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.859375f, 0.3984375f, 1.f, 0.3984375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.07421875f, 0.58203125f, 0.2265625f, 0.58203125f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2265625f, 0.58203125f, 0.2265625f, 0.66796875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2265625f, 0.66796875f, 0.390625f, 0.66796875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.390625f, 0.66796875f, 0.390625f, 0.81640625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.390625f, 0.81640625f, 0.515625f, 0.81640625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.515625f, 0.81640625f, 0.515625f, 0.7421875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.515625f, 0.7421875f, 0.734375f, 0.7421875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.78125f, 0.81640625f, 0.859375f, 0.81640625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.859375f, 0.81640625f, 0.859375f, 0.90234375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.859375f, 0.90234375f, 1.f, 0.90234375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
};
/* levels/b30/bitmaps/metal strips wide 1 */
static const struct bsp_cad_op astra_12_17[] = {
    { { 0.3017578125f, 0.f, 0.3251953125f, 1.f }, { 1.f, -0.016f, 0.0078125f, 0.32f }, { 1.f, 0.294f, 0.288f, 0.264f } },
    { { 0.f, 1.f, 0.0029296875f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.0693359375f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.1064453125f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.3017578125f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.3251953125f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.453125f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.5087890625f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.7978515625f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.8203125f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.8837890625f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.9541015625f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.9951171875f, 0.00064453125f }, { 0.00140625f, 0.21f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.0029296875f, 0.609375f, 0.0693359375f, 0.609375f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.0693359375f, 0.609375f, 0.0966796875f, 0.71875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.0966796875f, 0.71875f, 0.0966796875f, 1.f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1064453125f, 0.f, 0.1064453125f, 0.3515625f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1064453125f, 0.3515625f, 0.1259765625f, 0.4296875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1259765625f, 0.4296875f, 0.15625f, 0.4296875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.15625f, 0.4296875f, 0.15625f, 0.1171875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.15625f, 0.1171875f, 0.171875f, 0.0546875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.173828125f, 0.3515625f, 0.216796875f, 0.3515625f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.216796875f, 0.3515625f, 0.259765625f, 0.1796875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.259765625f, 0.1796875f, 0.259765625f, 0.f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3251953125f, 0.1171875f, 0.361328125f, 0.1171875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.361328125f, 0.1171875f, 0.40234375f, 0.28125f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.40234375f, 0.28125f, 0.40234375f, 0.4296875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.40234375f, 0.4296875f, 0.453125f, 0.4296875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.5087890625f, 0.25f, 0.53515625f, 0.25f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.53515625f, 0.25f, 0.5751953125f, 0.41015625f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.5751953125f, 0.41015625f, 0.5751953125f, 0.7421875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.5751953125f, 0.7421875f, 0.6259765625f, 0.7421875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6259765625f, 0.7421875f, 0.6787109375f, 0.53125f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6787109375f, 0.53125f, 0.6787109375f, 0.f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7978515625f, 0.4296875f, 0.771484375f, 0.4296875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.771484375f, 0.4296875f, 0.7265625f, 0.25f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7265625f, 0.25f, 0.7265625f, 0.f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8203125f, 0.7421875f, 0.8583984375f, 0.7421875f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8583984375f, 0.7421875f, 0.8837890625f, 0.640625f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8837890625f, 0.640625f, 0.8837890625f, 0.3515625f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8837890625f, 0.3515625f, 0.9541015625f, 0.3515625f }, { 0.0025390625f, 0.00515625f, 0.23f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
};
/* levels/b30/bitmaps/metal panels generator */
static const struct bsp_cad_op astra_12_18[] = {
    { { 0.5078125f, 0.f, 0.603515625f, 1.f }, { 1.f, -0.032f, 0.00390625f, 0.32f }, { 1.f, 0.215f, 0.227f, 0.23f } },
    { { 0.f, 1.f, 0.501953125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.609375f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.98828125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 0.501953125f, 0.595703125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.609375f, 0.248046875f, 0.658203125f, 0.248046875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.658203125f, 0.248046875f, 0.68359375f, 0.22265625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.68359375f, 0.22265625f, 0.68359375f, 0.181640625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.68359375f, 0.181640625f, 0.7109375f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7109375f, 0.158203125f, 0.75f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.75f, 0.158203125f, 0.75f, 0.f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.849609375f, 0.f, 0.849609375f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.849609375f, 0.158203125f, 0.888671875f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.888671875f, 0.158203125f, 0.9140625f, 0.18359375f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.9140625f, 0.18359375f, 0.9140625f, 0.22265625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.9140625f, 0.22265625f, 0.939453125f, 0.248046875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.939453125f, 0.248046875f, 0.98828125f, 0.248046875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6484375f, 0.4765625f, 0.673828125f, 0.451171875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.673828125f, 0.451171875f, 0.923828125f, 0.451171875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.923828125f, 0.451171875f, 0.94921875f, 0.4765625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.94921875f, 0.4765625f, 0.94921875f, 0.869140625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.94921875f, 0.869140625f, 0.923828125f, 0.89453125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.923828125f, 0.89453125f, 0.673828125f, 0.89453125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.673828125f, 0.89453125f, 0.6484375f, 0.869140625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6484375f, 0.869140625f, 0.6484375f, 0.4765625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6640625f, 0.47265625f, 0.7109375f, 0.51953125f }, { 0.00283203125f, 0.00390625f, 0.21f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.517578125f, 0.080078125f, 0.595703125f, 0.095703125f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.1279296875f, 0.595703125f, 0.1435546875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.177734375f, 0.595703125f, 0.193359375f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.228515625f, 0.595703125f, 0.244140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.27734375f, 0.595703125f, 0.29296875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.326171875f, 0.595703125f, 0.341796875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.3779296875f, 0.595703125f, 0.3935546875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.42578125f, 0.595703125f, 0.44140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.4775390625f, 0.595703125f, 0.4931640625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.52734375f, 0.595703125f, 0.54296875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.576171875f, 0.595703125f, 0.591796875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.6259765625f, 0.595703125f, 0.6416015625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.67578125f, 0.595703125f, 0.69140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.724609375f, 0.595703125f, 0.740234375f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.87890625f, 0.595703125f, 0.89453125f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.92578125f, 0.595703125f, 0.94140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
};
/* levels/c20/bitmaps/metal panels generator-copper */
static const struct bsp_cad_op astra_12_19[] = {
    { { 0.5078125f, 0.f, 0.603515625f, 1.f }, { 1.f, -0.032f, 0.00390625f, 0.32f }, { 1.f, 0.215f, 0.227f, 0.23f } },
    { { 0.f, 1.f, 0.501953125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.609375f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.98828125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 0.501953125f, 0.595703125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.609375f, 0.248046875f, 0.658203125f, 0.248046875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.658203125f, 0.248046875f, 0.68359375f, 0.22265625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.68359375f, 0.22265625f, 0.68359375f, 0.181640625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.68359375f, 0.181640625f, 0.7109375f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7109375f, 0.158203125f, 0.75f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.75f, 0.158203125f, 0.75f, 0.f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.849609375f, 0.f, 0.849609375f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.849609375f, 0.158203125f, 0.888671875f, 0.158203125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.888671875f, 0.158203125f, 0.9140625f, 0.18359375f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.9140625f, 0.18359375f, 0.9140625f, 0.22265625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.9140625f, 0.22265625f, 0.939453125f, 0.248046875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.939453125f, 0.248046875f, 0.98828125f, 0.248046875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6484375f, 0.4765625f, 0.673828125f, 0.451171875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.673828125f, 0.451171875f, 0.923828125f, 0.451171875f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.923828125f, 0.451171875f, 0.94921875f, 0.4765625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.94921875f, 0.4765625f, 0.94921875f, 0.869140625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.94921875f, 0.869140625f, 0.923828125f, 0.89453125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.923828125f, 0.89453125f, 0.673828125f, 0.89453125f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.673828125f, 0.89453125f, 0.6484375f, 0.869140625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6484375f, 0.869140625f, 0.6484375f, 0.4765625f }, { 0.0013671875f, 0.00283203125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6640625f, 0.47265625f, 0.7109375f, 0.51953125f }, { 0.00283203125f, 0.00390625f, 0.21f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.517578125f, 0.080078125f, 0.595703125f, 0.095703125f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.1279296875f, 0.595703125f, 0.1435546875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.177734375f, 0.595703125f, 0.193359375f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.228515625f, 0.595703125f, 0.244140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.27734375f, 0.595703125f, 0.29296875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.326171875f, 0.595703125f, 0.341796875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.3779296875f, 0.595703125f, 0.3935546875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.42578125f, 0.595703125f, 0.44140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.4775390625f, 0.595703125f, 0.4931640625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.52734375f, 0.595703125f, 0.54296875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.576171875f, 0.595703125f, 0.591796875f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.6259765625f, 0.595703125f, 0.6416015625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.67578125f, 0.595703125f, 0.69140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.724609375f, 0.595703125f, 0.740234375f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.87890625f, 0.595703125f, 0.89453125f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
    { { 0.517578125f, 0.92578125f, 0.595703125f, 0.94140625f }, { 3.f, 0.034f, 0.00185546875f, 0.015f }, { 1.f, 0.78f, 0.848f, 0.86f } },
};


/* ============================================================================
 * WAVE 12C · COVENANT SHIP INTERIOR HERO CAD-TILE RECIPES (Profiles 20..27)
 * Authored & verified by Astra (build/handoff/wave12/C/recipes.inc)
 * ============================================================================ */

/* levels/a50/bitmaps/covenant metal generic */
static const struct bsp_cad_op astra_12_20[] = {
    { { 0.f, 1.f, 0.5f, 0.000546875f }, { 0.0018359375f, 0.047f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.484375f, 0.0003515625f }, { 0.0013671875f, 0.03f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
};
/* levels/a50/bitmaps/covenant metal strips wide */
static const struct bsp_cad_op astra_12_21[] = {
    { { 0.888671875f, 0.f, 0.9580078125f, 1.f }, { 4.f, -0.054f, 0.01171875f, 0.02f }, { 1.f, 0.349f, 0.323f, 0.437f } },
    { { 0.6494140625f, 0.f, 0.8486328125f, 1.f }, { 4.f, 0.024f, 0.01171875f, 0.04f }, { 1.f, 0.582f, 0.55f, 0.651f } },
    { { 0.f, 1.f, 0.001953125f, 0.00107421875f }, { 0.0021484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.248046875f, 0.00107421875f }, { 0.0021484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.2548828125f, 0.00107421875f }, { 0.0021484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.5732421875f, 0.00107421875f }, { 0.0021484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.6044921875f, 0.00107421875f }, { 0.0021484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.888671875f, 0.00107421875f }, { 0.0021484375f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.001953125f, 0.248046875f, 0.50390625f, 0.00234375f }, { 0.005859375f, 0.31f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.0234375f, 0.078125f, 0.2236328125f, 0.421875f }, { 0.00703125f, 0.009765625f, 0.19f, 0.61f }, { 11.f, 0.15234375f, -1.f, -1.f } },
    { { 0.0576171875f, 0.125f, 0.1904296875f, 0.375f }, { 0.004296875f, 0.006640625f, 0.19f, 0.61f }, { 11.f, 0.11328125f, -1.f, -1.f } },
    { { 0.0234375f, 0.58203125f, 0.2236328125f, 0.92578125f }, { 0.00703125f, 0.009765625f, 0.19f, 0.61f }, { 11.f, 0.15234375f, -1.f, -1.f } },
    { { 0.0576171875f, 0.62890625f, 0.1904296875f, 0.87890625f }, { 0.004296875f, 0.006640625f, 0.19f, 0.61f }, { 11.f, 0.11328125f, -1.f, -1.f } },
    { { 0.2548828125f, 0.3359375f, 0.3408203125f, 0.3359375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3408203125f, 0.3359375f, 0.3896484375f, 0.140625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3896484375f, 0.140625f, 0.4384765625f, 0.140625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.4384765625f, 0.140625f, 0.4873046875f, 0.3359375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.4873046875f, 0.3359375f, 0.5732421875f, 0.3359375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2548828125f, 0.671875f, 0.3408203125f, 0.671875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3408203125f, 0.671875f, 0.3896484375f, 0.8671875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3896484375f, 0.8671875f, 0.4384765625f, 0.8671875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.4384765625f, 0.8671875f, 0.4873046875f, 0.671875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.4873046875f, 0.671875f, 0.5732421875f, 0.671875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3623046875f, 0.375f, 0.466796875f, 0.6328125f }, { 0.006640625f, 0.008203125f, 0.25f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.8486328125f, 0.f, 0.8486328125f, 0.14453125f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8486328125f, 0.14453125f, 0.806640625f, 0.3203125f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.806640625f, 0.3203125f, 0.806640625f, 0.6796875f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.806640625f, 0.6796875f, 0.8486328125f, 0.85546875f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8486328125f, 0.85546875f, 0.8486328125f, 1.f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.814453125f, 0.f, 0.7578125f, 0.2421875f }, { 0.0072265625f, 0.0125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7578125f, 0.2421875f, 0.7578125f, 0.7578125f }, { 0.0072265625f, 0.0125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7578125f, 0.7578125f, 0.814453125f, 1.f }, { 0.0072265625f, 0.0125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8388671875f, 0.47265625f, 0.8564453125f, 0.54296875f }, { 0.00625f, 0.00859375f, 0.25f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.6494140625f, 0.f, 0.6494140625f, 0.14453125f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6494140625f, 0.14453125f, 0.69140625f, 0.3203125f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.69140625f, 0.3203125f, 0.69140625f, 0.6796875f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.69140625f, 0.6796875f, 0.6494140625f, 0.85546875f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6494140625f, 0.85546875f, 0.6494140625f, 1.f }, { 0.00859375f, 0.015625f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.68359375f, 0.f, 0.740234375f, 0.2421875f }, { 0.0072265625f, 0.0125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.740234375f, 0.2421875f, 0.740234375f, 0.7578125f }, { 0.0072265625f, 0.0125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.740234375f, 0.7578125f, 0.68359375f, 1.f }, { 0.0072265625f, 0.0125f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6416015625f, 0.47265625f, 0.6591796875f, 0.54296875f }, { 0.00625f, 0.00859375f, 0.25f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
};
/* levels/a50/bitmaps/covenant metal panel */
static const struct bsp_cad_op astra_12_22[] = {
    { { 0.f, 1.f, 0.125f, 0.0017578125f }, { 0.005078125f, 0.17f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.875f, 0.0017578125f }, { 0.005078125f, 0.17f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.01171875f, 0.003515625f }, { 0.00546875f, 0.22f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.00390625f, 0.00390625f, 0.009765625f, 0.01953125f }, { 7.f, 0.01953125f, 0.0021484375f, 0.17f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.86328125f, 0.00390625f, 0.869140625f, 0.01953125f }, { 7.f, 0.01953125f, 0.0021484375f, 0.17f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.98828125f, 0.003515625f }, { 0.00546875f, 0.22f, 0.38f, 0.f }, { 2.f, -1.f, -1.f, -1.f } },
    { { 0.00390625f, 0.98046875f, 0.009765625f, 0.99609375f }, { 7.f, 0.01953125f, 0.0021484375f, 0.17f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.86328125f, 0.98046875f, 0.869140625f, 0.99609375f }, { 7.f, 0.01953125f, 0.0021484375f, 0.17f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.125f, 0.09375f, 0.875f, 0.29296875f }, { 0.0024609375f, 0.0037890625f, 0.15f, 0.61f }, { 11.f, 0.05859375f, -1.f, -1.f } },
    { { 0.203125f, 0.1640625f, 0.296875f, 0.28125f }, { 0.001796875f, 0.0034765625f, 0.14f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
    { { 0.25f, 0.15625f, 0.25f, 0.23046875f }, { 0.0046875f, 0.005859375f, 0.154f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.703125f, 0.1640625f, 0.796875f, 0.28125f }, { 0.001796875f, 0.0034765625f, 0.14f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
    { { 0.75f, 0.15625f, 0.75f, 0.23046875f }, { 0.0046875f, 0.005859375f, 0.154f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.125f, 0.59375f, 0.875f, 0.79296875f }, { 0.0024609375f, 0.0037890625f, 0.15f, 0.61f }, { 11.f, 0.05859375f, -1.f, -1.f } },
    { { 0.203125f, 0.6640625f, 0.296875f, 0.78125f }, { 0.001796875f, 0.0034765625f, 0.14f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
    { { 0.25f, 0.65625f, 0.25f, 0.73046875f }, { 0.0046875f, 0.005859375f, 0.154f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.703125f, 0.6640625f, 0.796875f, 0.78125f }, { 0.001796875f, 0.0034765625f, 0.14f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
    { { 0.75f, 0.65625f, 0.75f, 0.73046875f }, { 0.0046875f, 0.005859375f, 0.154f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.125f, 0.375f, 0.2890625f, 0.375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2890625f, 0.375f, 0.3828125f, 0.46875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3828125f, 0.46875f, 0.6171875f, 0.46875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6171875f, 0.46875f, 0.7109375f, 0.375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7109375f, 0.375f, 0.875f, 0.375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.125f, 0.60546875f, 0.2890625f, 0.60546875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2890625f, 0.60546875f, 0.3828125f, 0.51171875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.3828125f, 0.51171875f, 0.6171875f, 0.51171875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6171875f, 0.51171875f, 0.7109375f, 0.60546875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7109375f, 0.60546875f, 0.875f, 0.60546875f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
};
/* levels/a50/bitmaps/covenant alpha grate */
static const struct bsp_cad_op astra_12_23[] = {
    { { 0.19921875f, 0.07421875f, 0.80078125f, 0.1796875f }, { 0.012109375f, 0.00546875f, 0.18f, 0.61f }, { 11.f, 0.052734375f, 0.51953125f, 0.48046875f } },
    { { 0.265625f, 0.126953125f, 0.734375f, 0.126953125f }, { 0.02578125f, 0.004296875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.19921875f, 0.3125f, 0.80078125f, 0.41796875f }, { 0.012109375f, 0.00546875f, 0.18f, 0.61f }, { 11.f, 0.052734375f, 0.51953125f, 0.48046875f } },
    { { 0.265625f, 0.365234375f, 0.734375f, 0.365234375f }, { 0.02578125f, 0.004296875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.265625f, 0.244140625f, 0.734375f, 0.244140625f }, { 0.02578125f, 0.004296875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.046875f, 0.0859375f, 0.046875f, 0.3984375f }, { 0.01171875f, 0.0048828125f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.953125f, 0.0859375f, 0.953125f, 0.3984375f }, { 0.01171875f, 0.0048828125f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.021484375f, 0.16796875f, 0.158203125f, 0.3203125f }, { 0.008203125f, 0.005390625f, 0.15f, 0.7f }, { 11.f, -1.f, 0.08203125f, 0.171875f } },
    { { 0.1015625f, 0.2109375f, 0.1015625f, 0.27734375f }, { 0.01953125f, 0.00625f, 0.105f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.841796875f, 0.16796875f, 0.978515625f, 0.3203125f }, { 0.008203125f, 0.005390625f, 0.15f, 0.7f }, { 11.f, -1.f, 0.828125f, 0.91796875f } },
    { { 0.8984375f, 0.2109375f, 0.8984375f, 0.27734375f }, { 0.01953125f, 0.00625f, 0.105f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.19921875f, 0.58203125f, 0.80078125f, 0.6875f }, { 0.012109375f, 0.00546875f, 0.18f, 0.61f }, { 11.f, 0.052734375f, 0.51953125f, 0.48046875f } },
    { { 0.265625f, 0.634765625f, 0.734375f, 0.634765625f }, { 0.02578125f, 0.004296875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.19921875f, 0.8203125f, 0.80078125f, 0.92578125f }, { 0.012109375f, 0.00546875f, 0.18f, 0.61f }, { 11.f, 0.052734375f, 0.51953125f, 0.48046875f } },
    { { 0.265625f, 0.873046875f, 0.734375f, 0.873046875f }, { 0.02578125f, 0.004296875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.265625f, 0.751953125f, 0.734375f, 0.751953125f }, { 0.02578125f, 0.004296875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.046875f, 0.59375f, 0.046875f, 0.90625f }, { 0.01171875f, 0.0048828125f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.953125f, 0.59375f, 0.953125f, 0.90625f }, { 0.01171875f, 0.0048828125f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.021484375f, 0.67578125f, 0.158203125f, 0.828125f }, { 0.008203125f, 0.005390625f, 0.15f, 0.7f }, { 11.f, -1.f, 0.08203125f, 0.171875f } },
    { { 0.1015625f, 0.71875f, 0.1015625f, 0.78515625f }, { 0.01953125f, 0.00625f, 0.105f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.841796875f, 0.67578125f, 0.978515625f, 0.828125f }, { 0.008203125f, 0.005390625f, 0.15f, 0.7f }, { 11.f, -1.f, 0.828125f, 0.91796875f } },
    { { 0.8984375f, 0.71875f, 0.8984375f, 0.78515625f }, { 0.01953125f, 0.00625f, 0.105f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
};
/* levels/a50/bitmaps/covenant metal strips narrow */
static const struct bsp_cad_op astra_12_24[] = {
    { { 0.486328125f, 0.f, 0.89453125f, 1.f }, { 4.f, -0.018f, 0.0078125f, 0.04f }, { 1.f, 0.32f, 0.377f, 0.52f } },
    { { 0.533203125f, 0.f, 0.876953125f, 1.f }, { 4.f, 0.04f, 0.01171875f, 0.08f }, { 1.f, 0.385f, 0.571f, 0.71f } },
    { { 0.f, 1.f, 0.0078125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.486328125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.515625f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.89453125f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.91015625f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.9921875f, 0.001171875f }, { 0.0029296875f, 0.31f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.50390625f, 0.2421875f, 0.5625f, 0.7578125f }, { 0.0041015625f, 0.00703125f, 0.16f, 0.61f }, { 11.f, 0.0546875f, -1.f, -1.f } },
    { { 0.525390625f, 0.3046875f, 0.541015625f, 0.3359375f }, { 0.003515625f, 0.0052734375f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.525390625f, 0.6640625f, 0.541015625f, 0.6953125f }, { 0.003515625f, 0.0052734375f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.84765625f, 0.2421875f, 0.90625f, 0.7578125f }, { 0.0041015625f, 0.00703125f, 0.16f, 0.61f }, { 11.f, 0.0546875f, -1.f, -1.f } },
    { { 0.869140625f, 0.3046875f, 0.884765625f, 0.3359375f }, { 0.003515625f, 0.0052734375f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.869140625f, 0.6640625f, 0.884765625f, 0.6953125f }, { 0.003515625f, 0.0052734375f, 0.19f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.978515625f, 0.f, 0.978515625f, 0.17578125f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.978515625f, 0.17578125f, 0.958984375f, 0.2109375f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.958984375f, 0.2109375f, 0.958984375f, 0.78515625f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.958984375f, 0.78515625f, 0.978515625f, 0.82421875f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.978515625f, 0.82421875f, 0.978515625f, 1.f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.923828125f, 0.f, 0.923828125f, 0.17578125f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.923828125f, 0.17578125f, 0.943359375f, 0.2109375f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.943359375f, 0.2109375f, 0.943359375f, 0.78515625f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.943359375f, 0.78515625f, 0.923828125f, 0.82421875f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.923828125f, 0.82421875f, 0.923828125f, 1.f }, { 0.00546875f, 0.0068359375f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
};
/* levels/a50/bitmaps/covenant circuits */
static const struct bsp_cad_op astra_12_25[] = {
    { { 0.02734375f, 0.01953125f, 0.02734375f, 0.39453125f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.18359375f, 0.1875f, 0.18359375f, 0.70703125f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.26953125f, 0.0703125f, 0.26953125f, 0.40625f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.4375f, 0.24609375f, 0.4375f, 0.59375f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.5078125f, 0.015625f, 0.5078125f, 0.640625f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.703125f, 0.125f, 0.703125f, 0.24609375f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.703125f, 0.42578125f, 0.703125f, 0.69921875f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.82421875f, 0.39453125f, 0.82421875f, 0.5234375f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.921875f, 0.58203125f, 0.921875f, 0.8828125f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.96484375f, 0.44921875f, 0.96484375f, 0.76171875f }, { 0.00625f, 0.0055859375f, 0.16f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6015625f, 0.328125f, 0.703125f, 0.24609375f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.703125f, 0.24609375f, 0.80078125f, 0.33203125f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.6015625f, 0.76171875f, 0.703125f, 0.6796875f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.703125f, 0.6796875f, 0.80078125f, 0.76171875f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.703125f, 0.63671875f, 0.82421875f, 0.5234375f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.82421875f, 0.5234375f, 0.921875f, 0.625f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.375f, 0.78515625f, 0.375f, 0.6640625f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.375f, 0.6640625f, 0.4453125f, 0.58984375f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.23046875f, 1.f, 0.23046875f, 0.859375f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.23046875f, 0.859375f, 0.546875f, 0.859375f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.546875f, 0.859375f, 0.62890625f, 0.77734375f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.015625f, 0.5546875f, 0.140625f, 0.6796875f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.140625f, 0.6796875f, 0.140625f, 0.80078125f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.55859375f, 0.140625f, 0.67578125f, 0.01953125f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.67578125f, 0.01953125f, 0.73828125f, 0.01953125f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.73828125f, 0.01953125f, 0.875f, 0.15625f }, { 0.005078125f, 0.005859375f, 0.19f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.2421875f, 0.18359375f, 0.296875f, 0.30078125f }, { 0.0023828125f, 0.0037890625f, 0.155f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
    { { 0.67578125f, 0.12890625f, 0.73046875f, 0.24609375f }, { 0.0023828125f, 0.0037890625f, 0.155f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
    { { 0.796875f, 0.40234375f, 0.8515625f, 0.51953125f }, { 0.0023828125f, 0.0037890625f, 0.155f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
    { { 0.89453125f, 0.65625f, 0.94921875f, 0.7734375f }, { 0.0023828125f, 0.0037890625f, 0.155f, 0.61f }, { 11.f, 0.0234375f, -1.f, -1.f } },
};
/* levels/a50/bitmaps/covenant cor floor */
static const struct bsp_cad_op astra_12_26[] = {
    { { 0.015625f, 0.015625f, 0.984375f, 0.984375f }, { 0.0025f, 0.00453125f, 0.128f, 0.61f }, { 11.f, 0.14453125f, -1.f, -1.f } },
    { { 0.046875f, 0.046875f, 0.953125f, 0.953125f }, { 0.0013671875f, 0.00359375f, 0.087f, 0.61f }, { 11.f, 0.1171875f, -1.f, -1.f } },
};
/* levels/a50/bitmaps/covenant rounded caripace */
static const struct bsp_cad_op astra_12_27[] = {
    { { 0.546875f, 0.015625f, 0.765625f, 0.015625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.765625f, 0.015625f, 0.79296875f, 0.0390625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.79296875f, 0.0390625f, 0.8515625f, 0.3515625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8515625f, 0.3515625f, 0.8359375f, 0.4296875f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8359375f, 0.4296875f, 0.8671875f, 0.58984375f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8671875f, 0.58984375f, 0.8984375f, 0.6171875f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8984375f, 0.6171875f, 0.9609375f, 0.9140625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.9609375f, 0.9140625f, 0.9375f, 0.984375f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.9375f, 0.984375f, 0.5546875f, 0.984375f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8359375f, 0.f, 0.8359375f, 0.12109375f }, { 0.0056640625f, 0.0076171875f, 0.3f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8359375f, 0.12109375f, 0.9765625f, 0.8359375f }, { 0.0056640625f, 0.0076171875f, 0.3f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.9765625f, 0.8359375f, 0.9765625f, 0.9765625f }, { 0.0056640625f, 0.0076171875f, 0.3f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.84375f, 0.1328125f, 0.8125f, 0.140625f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.87109375f, 0.28515625f, 0.83984375f, 0.29296875f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.90625f, 0.48046875f, 0.875f, 0.48828125f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.94921875f, 0.6953125f, 0.91796875f, 0.703125f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.453125f, 0.015625f, 0.234375f, 0.015625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.234375f, 0.015625f, 0.20703125f, 0.0390625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.20703125f, 0.0390625f, 0.1484375f, 0.3515625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1484375f, 0.3515625f, 0.1640625f, 0.4296875f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1640625f, 0.4296875f, 0.1328125f, 0.58984375f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1328125f, 0.58984375f, 0.1015625f, 0.6171875f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1015625f, 0.6171875f, 0.0390625f, 0.9140625f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.0390625f, 0.9140625f, 0.0625f, 0.984375f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.0625f, 0.984375f, 0.4453125f, 0.984375f }, { 0.004765625f, 0.0078125f, 0.25f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1640625f, 0.f, 0.1640625f, 0.12109375f }, { 0.0056640625f, 0.0076171875f, 0.3f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.1640625f, 0.12109375f, 0.0234375f, 0.8359375f }, { 0.0056640625f, 0.0076171875f, 0.3f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.0234375f, 0.8359375f, 0.0234375f, 0.9765625f }, { 0.0056640625f, 0.0076171875f, 0.3f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.15625f, 0.1328125f, 0.1875f, 0.140625f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.12890625f, 0.28515625f, 0.16015625f, 0.29296875f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.09375f, 0.48046875f, 0.125f, 0.48828125f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.05078125f, 0.6953125f, 0.08203125f, 0.703125f }, { 0.00625f, 0.004375f, 0.18f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.453125f, 0.02734375f, 0.546875f, 0.02734375f }, { 0.009375f, 0.0046875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.453125f, 0.97265625f, 0.546875f, 0.97265625f }, { 0.009375f, 0.0046875f, 0.21f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
};

/* Wave 12B exterior narrow trim (Profile 28 — a30/b30/b40/c40/beavercreek) */
/* Engine assigns profile ID when integrating. */
static const struct bsp_cad_op astra_narrow_ext_ops[] = {
    { { 0.208984375f, 0.f, 0.330078125f, 1.f }, { 3.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.394f, 0.391f, 0.39f } },
    { { 0.365234375f, 0.f, 0.734375f, 1.f }, { 3.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.41f, 0.4f, 0.39f } },
    { { 0.759765625f, 0.f, 0.9375f, 1.f }, { 1.f, 0.036f, 0.0078125f, 0.32f }, { 1.f, 0.276f, 0.258f, 0.22f } },
    { { 0.f, 1.f, 0.01171875f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.189453125f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.208984375f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.330078125f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.357421875f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.734375f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.744140625f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.9375f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.955078125f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.f, 1.f, 0.990234375f, 0.00146484375f }, { 0.0021484375f, 0.27f, 0.38f, 0.f }, { 3.f, -1.f, -1.f, -1.f } },
    { { 0.189453125f, 0.09765625f, 0.12890625f, 0.09765625f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.12890625f, 0.09765625f, 0.025390625f, 0.3046875f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.025390625f, 0.3046875f, 0.01171875f, 0.3046875f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.01171875f, 0.6875f, 0.025390625f, 0.6875f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.025390625f, 0.6875f, 0.12890625f, 0.8984375f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.12890625f, 0.8984375f, 0.189453125f, 0.8984375f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.01171875f, 0.390625f, 0.05859375f, 0.390625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.05859375f, 0.390625f, 0.080078125f, 0.4375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.080078125f, 0.4375f, 0.080078125f, 0.5625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.080078125f, 0.5625f, 0.05859375f, 0.609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.05859375f, 0.609375f, 0.01171875f, 0.609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.01953125f, 0.22265625f, 0.041015625f, 0.265625f }, { 0.0025390625f, 0.004296875f, 0.175f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.1640625f, 0.125f, 0.177734375f, 0.15234375f }, { 0.002265625f, 0.0034765625f, 0.185f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.935546875f, 0.09765625f, 0.875f, 0.09765625f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.875f, 0.09765625f, 0.771484375f, 0.3046875f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.771484375f, 0.3046875f, 0.7578125f, 0.3046875f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7578125f, 0.6875f, 0.771484375f, 0.6875f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.771484375f, 0.6875f, 0.875f, 0.8984375f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.875f, 0.8984375f, 0.935546875f, 0.8984375f }, { 0.003671875f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.7578125f, 0.390625f, 0.8046875f, 0.390625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8046875f, 0.390625f, 0.826171875f, 0.4375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.826171875f, 0.4375f, 0.826171875f, 0.5625f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.826171875f, 0.5625f, 0.8046875f, 0.609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.8046875f, 0.609375f, 0.7578125f, 0.609375f }, { 0.002734375f, 0.0056640625f, 0.32f, 0.44f }, { 7.f, -1.f, -1.f, -1.f } },
    { { 0.765625f, 0.22265625f, 0.787109375f, 0.265625f }, { 0.0025390625f, 0.004296875f, 0.175f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.91015625f, 0.125f, 0.923828125f, 0.15234375f }, { 0.002265625f, 0.0034765625f, 0.185f, 0.7f }, { 11.f, -1.f, -1.f, -1.f } },
    { { 0.2109375f, 0.19140625f, 0.240234375f, 0.20703125f }, { -4.f, 0.2f, 0.003f, 0.13f }, { 10.f, -1.f, -1.f, -1.f } },
    { { 0.296875f, 0.19140625f, 0.328125f, 0.20703125f }, { -4.f, 0.2f, 0.003f, 0.13f }, { 10.f, -1.f, -1.f, -1.f } },
};

static const struct bsp_cad_recipe bsp_cad_recipes[] = {
	/* UNSC Pillar of Autumn / Maw (Profiles 0..9 — 10/10 complete!) */
	{
		0u, 1024u, 1024u, BSP_CAD_MAT_DECK_COAT, 1.0f, 0.45f,
		{ 0.37f, 0.38f, 0.39f },
		bsp_cad_ops_unsc_steel_light,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_steel_light) / sizeof(bsp_cad_ops_unsc_steel_light[0])),
		0.0f
	},
	{
		1u, 1024u, 1024u, BSP_CAD_MAT_FRAME_COAT, 1.0f, 0.40f,
		{ 0.20f, 0.21f, 0.22f },
		bsp_cad_ops_unsc_steel,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_steel) / sizeof(bsp_cad_ops_unsc_steel[0])),
		0.0f
	},
	{
		2u, 2048u, 2048u, BSP_CAD_MAT_DECK_COAT, 1.0f, 0.38f,
		{ 0.405f, 0.419f, 0.428f },
		bsp_cad_ops_unsc_panel_scuff,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panel_scuff) / sizeof(bsp_cad_ops_unsc_panel_scuff[0])),
		0.0f
	},
	{
		3u, 2048u, 512u, BSP_CAD_MAT_WALL_COAT, 4.0f, 0.35f,
		{ 0.56f, 0.55f, 0.50f },
		bsp_cad_ops_unsc_panel_strip,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panel_strip) / sizeof(bsp_cad_ops_unsc_panel_strip[0])),
		0.0f
	},
	{
		4u, 2048u, 2048u, BSP_CAD_MAT_FORGED_GUNMETAL, 1.0f, 0.35f,
		{ 0.22f, 0.23f, 0.24f },
		bsp_cad_ops_unsc_tech_rack_plate,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_tech_rack_plate) / sizeof(bsp_cad_ops_unsc_tech_rack_plate[0])),
		0.0f
	},
	{
		5u, 2048u, 2048u, BSP_CAD_MAT_WALL_COAT, 1.0f, 0.35f,
		{ 0.65f, 0.62f, 0.55f },
		bsp_cad_ops_unsc_panel_generic,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panel_generic) / sizeof(bsp_cad_ops_unsc_panel_generic[0])),
		0.0f
	},
	{
		6u, 2048u, 512u, BSP_CAD_MAT_FRAME_COAT, 4.0f, 0.33f,
		{ 0.155f, 0.150f, 0.145f },
		astra_12_6,
		(uint32_t)(sizeof(astra_12_6) / sizeof(astra_12_6[0])),
		0.0f
	},
	{
		7u, 2048u, 512u, BSP_CAD_MAT_ENAMEL_PAINT, 4.0f, 0.35f,
		{ 0.70f, 0.71f, 0.72f },
		bsp_cad_ops_unsc_panels_airlock,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panels_airlock) / sizeof(bsp_cad_ops_unsc_panels_airlock[0])),
		0.0f
	},
	{
		8u, 1024u, 512u, BSP_CAD_MAT_ROLLED_STEEL, 2.0f, 0.17f,
		{ 0.61f, 0.58f, 0.53f },
		astra_12_8,
		(uint32_t)(sizeof(astra_12_8) / sizeof(astra_12_8[0])),
		0.0f
	},
	{
		9u, 2048u, 2048u, BSP_CAD_MAT_ROLLED_STEEL, 1.0f, 0.42f,
		{ 0.36f, 0.37f, 0.38f },
		bsp_cad_ops_unsc_large_lt_steel,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_large_lt_steel) / sizeof(bsp_cad_ops_unsc_large_lt_steel[0])),
		0.0f
	},
	/* Forerunner Hero Architectural CAD-Tiles (Profiles 10..19 — 10/10 Wave 12B!) */
	{
		10u, 1024u, 1024u, BSP_CAD_MAT_ANODIZED_TITANIUM, 1.0f, 0.56f,
		{ 0.33f, 0.34f, 0.36f },
		astra_12_10,
		(uint32_t)(sizeof(astra_12_10) / sizeof(astra_12_10[0])),
		0.0f
	},
	{
		11u, 2048u, 2048u, BSP_CAD_MAT_ANODIZED_TITANIUM, 1.0f, 0.47f,
		{ 0.381f, 0.379f, 0.363f },
		astra_12_11,
		(uint32_t)(sizeof(astra_12_11) / sizeof(astra_12_11[0])),
		0.0f
	},
	{
		12u, 2048u, 512u, BSP_CAD_MAT_ANODIZED_TITANIUM, 4.0f, 0.47f,
		{ 0.466f, 0.467f, 0.466f },
		astra_12_12,
		(uint32_t)(sizeof(astra_12_12) / sizeof(astra_12_12[0])),
		0.0f
	},
	{
		13u, 2048u, 1024u, BSP_CAD_MAT_ANODIZED_TITANIUM, 2.0f, 0.47f,
		{ 0.422f, 0.435f, 0.444f },
		astra_12_13,
		(uint32_t)(sizeof(astra_12_13) / sizeof(astra_12_13[0])),
		0.0f
	},
	{
		14u, 2048u, 2048u, BSP_CAD_MAT_ANODIZED_TITANIUM, 1.0f, 0.72f,
		{ 0.464f, 0.460f, 0.422f },
		astra_12_14,
		(uint32_t)(sizeof(astra_12_14) / sizeof(astra_12_14[0])),
		0.78f
	},
	{
		15u, 1024u, 1024u, BSP_CAD_MAT_ANODIZED_TITANIUM, 1.0f, 0.56f,
		{ 0.431f, 0.386f, 0.301f },
		astra_12_15,
		(uint32_t)(sizeof(astra_12_15) / sizeof(astra_12_15[0])),
		0.0f
	},
	{
		16u, 2048u, 2048u, BSP_CAD_MAT_ANODIZED_TITANIUM, 1.0f, 0.74f,
		{ 0.303f, 0.281f, 0.232f },
		astra_12_16,
		(uint32_t)(sizeof(astra_12_16) / sizeof(astra_12_16[0])),
		0.80f
	},
	{
		17u, 2048u, 512u, BSP_CAD_MAT_ANODIZED_TITANIUM, 4.0f, 0.56f,
		{ 0.387f, 0.382f, 0.372f },
		astra_12_17,
		(uint32_t)(sizeof(astra_12_17) / sizeof(astra_12_17[0])),
		0.0f
	},
	{
		18u, 2048u, 2048u, BSP_CAD_MAT_ANODIZED_TITANIUM, 1.0f, 0.51f,
		{ 0.324f, 0.341f, 0.342f },
		astra_12_18,
		(uint32_t)(sizeof(astra_12_18) / sizeof(astra_12_18[0])),
		0.0f
	},
	{
		19u, 2048u, 2048u, BSP_CAD_MAT_ANODIZED_TITANIUM, 1.0f, 0.51f,
		{ 0.404f, 0.365f, 0.295f },
		astra_12_19,
		(uint32_t)(sizeof(astra_12_19) / sizeof(astra_12_19[0])),
		0.0f
	},
	/* Wave 12C Covenant ship interiors (Profiles 20..27 — a50 / d20) */
	{ 20u, 2048u, 2048u, BSP_CAD_MAT_COV_NANOLAMINATE, 1.f, 0.6f, { 0.464f, 0.506f, 0.608f }, astra_12_20, 2u, 0.0f },
	{ 21u, 2048u, 512u, BSP_CAD_MAT_COV_NANOLAMINATE, 4.f, 0.44f, { 0.496f, 0.458f, 0.59f }, astra_12_21, 42u, 0.0f },
	{ 22u, 2048u, 2048u, BSP_CAD_MAT_COV_NANOLAMINATE, 1.f, 0.59f, { 0.291f, 0.177f, 0.272f }, astra_12_22, 28u, 0.0f },
	{ 23u, 2048u, 2048u, BSP_CAD_MAT_COV_NANOLAMINATE, 1.f, 0.63f, { 0.45f, 0.494f, 0.571f }, astra_12_23, 22u, 0.0f },
	{ 24u, 2048u, 1024u, BSP_CAD_MAT_COV_NANOLAMINATE, 2.f, 0.54f, { 0.49f, 0.464f, 0.558f }, astra_12_24, 24u, 0.0f },
	{ 25u, 2048u, 2048u, BSP_CAD_MAT_COV_NANOLAMINATE, 1.f, 0.66f, { 0.309f, 0.266f, 0.473f }, astra_12_25, 30u, 0.0f },
	{ 26u, 2048u, 2048u, BSP_CAD_MAT_COV_NANOLAMINATE, 1.f, 0.61f, { 0.45f, 0.487f, 0.565f }, astra_12_26, 2u, 0.0f },
	{ 27u, 2048u, 2048u, BSP_CAD_MAT_COV_NANOLAMINATE, 1.f, 0.49f, { 0.546f, 0.497f, 0.595f }, astra_12_27, 34u, 0.0f },
	/* Wave 12B exterior narrow trim (Profile 28 — distinct layout from interior Profile 13) */
	{ 28u, 2048u, 1024u, BSP_CAD_MAT_ANODIZED_TITANIUM, 2.f, 0.64f, { 0.409f, 0.394f, 0.361f }, astra_narrow_ext_ops, 41u, 0.76f },
};

static inline const struct bsp_cad_recipe *bsp_cad_find_recipe(uint32_t profile_id)
{
	uint32_t i;

	for (i = 0u; i < (uint32_t)(sizeof(bsp_cad_recipes) / sizeof(bsp_cad_recipes[0])); i++)
	{
		if (bsp_cad_recipes[i].profile_id == profile_id)
			return &bsp_cad_recipes[i];
	}
	return NULL;
}

#endif /* RT_BSP_CAD_META_H */
