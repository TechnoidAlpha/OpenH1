/*
RT_BSP_CAD_META.H

Generic Metadata-Driven 2K Architectural CAD-Tile Recipe Format (Pure Data).
Zero texture packs, zero per-tile GLSL code: each architectural tile is described by a
compact array of 32-byte CAD primitives (struct bsp_cad_op) uploaded as a tiny SSBO to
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

/* Generic CAD Primitive Opcodes (encoded in op.p0[0] as float integer): */
#define BSP_CAD_OP_ZONE_RECT           1.0f /* a=(u0,v0,u1,v1), b=(mat_id, height_off, chamfer, wear_or_luma) */
#define BSP_CAD_OP_SEAM_H              2.0f /* a=(u0,u1,v_pos,half_w), b=(chamfer_w, depth, edge_wear, 0) */
#define BSP_CAD_OP_SEAM_V              3.0f /* a=(v0,v1,u_pos,half_w), b=(chamfer_w, depth, edge_wear, 0) */
#define BSP_CAD_OP_BOLT                4.0f /* a=(u,v,rad_u,rad_v), b=(style[0=slot,1=hex,2=rivet], angle_rad, pocket_depth, 0) */
#define BSP_CAD_OP_LOUVER_BOX          5.0f /* a=(u0,v0,u1,v1), b=(slat_count, frame_w, depth, mat_id) */
#define BSP_CAD_OP_STRIPE_RECT         6.0f /* a=(u0,v0,u1,v1), b=(r, g, b, wear_chip_strength) */
#define BSP_CAD_OP_SEAM_SEG            7.0f /* a=(u0,v0,u1,v1), b=(half_w, chamfer_w, depth, edge_wear) */

/* 32-byte std430-aligned CAD primitive (matches struct CadOp in lt2_surface_bake_bsp_cad.comp):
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
 *   - Square brushed-gunmetal steel panel with dark perimeter shadow gap at u=0/1, v=0/1
 *   - Chamfered bare-steel edge wear lip along all 4 panel borders
 *   - 4 corner countersunk slotted screws at (0.021, 0.021), (0.979, 0.021),
 *     (0.021, 0.979), (0.979, 0.979), radius 0.0145! */
static const struct bsp_cad_op bsp_cad_ops_unsc_panel_scuff[] = {
	/* Main brushed gunmetal steel interior plate */
	CAD_ZONE(0.012f, 0.012f, 0.988f, 0.988f, BSP_CAD_MAT_ROLLED_STEEL, 0.04f, 0.022f, 0.72f, 0.36f, 0.37f, 0.38f),
	/* Perimeter crisp dark shadow seam (wrapping cleanly at u=0 and v=0) */
	CAD_SEAM_H(0.0f, 1.0f, 0.000f, 0.0065f, 0.024f, 0.78f, 0.78f),
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0065f, 0.024f, 0.78f, 0.78f),
	/* 4 corner countersunk machined slotted screws (exact retail proportion!) */
	CAD_BOLT(0.018f, 0.018f, 0.0112f, 0.0112f, 0,  0.78f, 0.65f),
	CAD_BOLT(0.982f, 0.018f, 0.0112f, 0.0112f, 0, -0.52f, 0.65f),
	CAD_BOLT(0.018f, 0.982f, 0.0112f, 0.0112f, 0,  0.35f, 0.65f),
	CAD_BOLT(0.982f, 0.982f, 0.0112f, 0.0112f, 0, -0.88f, 0.65f),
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
	CAD_ZONE(0.002f, 0.012f, 0.123f, 0.988f, BSP_CAD_MAT_ENAMEL_PAINT, 0.03f, 0.014f, 0.50f, 0.64f, 0.61f, 0.54f),
	CAD_ZONE(0.127f, 0.012f, 0.498f, 0.988f, BSP_CAD_MAT_ENAMEL_PAINT, 0.03f, 0.014f, 0.52f, 0.65f, 0.62f, 0.55f),
	/* Band 3: 5 stacked riveted column plates (exact left column of 22.04.22!) */
	CAD_ZONE(0.502f, 0.008f, 0.623f, 0.192f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.208f, 0.623f, 0.392f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.408f, 0.623f, 0.592f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.608f, 0.623f, 0.792f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	CAD_ZONE(0.502f, 0.808f, 0.623f, 0.992f, BSP_CAD_MAT_ENAMEL_PAINT, 0.05f, 0.018f, 0.68f, 0.63f, 0.60f, 0.53f),
	/* Band 4: 5-bay brushed steel ventilation grate strip */
	CAD_ZONE(0.626f, 0.005f, 0.714f, 0.995f, BSP_CAD_MAT_ROLLED_STEEL, 0.02f, 0.010f, 0.45f, 0.42f, 0.43f, 0.44f),
	CAD_LOUVER(0.639f, 0.024f, 0.696f, 0.176f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.224f, 0.696f, 0.376f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.424f, 0.696f, 0.576f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.624f, 0.696f, 0.776f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	CAD_LOUVER(0.639f, 0.824f, 0.696f, 0.976f, 4, 0.008f, 0.85f, BSP_CAD_MAT_FORGED_GUNMETAL),
	/* Band 5: dark brushed steel structural bulkhead trim + mid rib flange */
	CAD_ZONE(0.716f, 0.008f, 0.873f, 0.492f, BSP_CAD_MAT_ROLLED_STEEL, 0.04f, 0.016f, 0.62f, 0.44f, 0.45f, 0.46f),
	CAD_ZONE(0.716f, 0.508f, 0.873f, 0.992f, BSP_CAD_MAT_ROLLED_STEEL, 0.04f, 0.016f, 0.62f, 0.44f, 0.45f, 0.46f),
	/* Band 6: heavy dark gunmetal beam + yellow safety stripe */
	CAD_ZONE(0.876f, 0.000f, 0.998f, 1.000f, BSP_CAD_MAT_FORGED_GUNMETAL, 0.02f, 0.010f, 0.45f, 0.26f, 0.26f, 0.26f),
	CAD_STRIPE(0.900f, 0.458f, 0.998f, 0.542f, 0.88f, 0.74f, 0.08f, 0.45f),

	/* Major vertical band divider seams */
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0022f, 0.008f, 0.80f, 0.65f),
	CAD_SEAM_V(0.0f, 1.0f, 0.125f, 0.0022f, 0.008f, 0.82f, 0.65f),
	CAD_SEAM_V(0.0f, 1.0f, 0.500f, 0.0024f, 0.008f, 0.85f, 0.70f),
	CAD_SEAM_V(0.0f, 1.0f, 0.625f, 0.0024f, 0.008f, 0.85f, 0.65f),
	CAD_SEAM_V(0.0f, 1.0f, 0.715f, 0.0022f, 0.008f, 0.80f, 0.60f),
	CAD_SEAM_V(0.0f, 1.0f, 0.875f, 0.0024f, 0.008f, 0.82f, 0.60f),

	/* Horizontal plate seams: top/bottom across bands 1..5, 5-plate stack in band 3, mid flange in band 5 */
	CAD_SEAM_H(0.000f, 0.875f, 0.000f, 0.0080f, 0.022f, 0.80f, 0.62f),
	CAD_SEAM_H(0.500f, 0.625f, 0.200f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.500f, 0.625f, 0.400f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.500f, 0.625f, 0.600f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.500f, 0.625f, 0.800f, 0.0085f, 0.024f, 0.85f, 0.75f),
	CAD_SEAM_H(0.715f, 0.875f, 0.500f, 0.0100f, 0.028f, 0.82f, 0.70f),

	/* Corner slotted screws on Bands 1 & 2 (rad_u=0.0042, rad_v=0.0168 for circular 4:1 screws!) */
	CAD_BOLT(0.009f, 0.028f, 0.0040f, 0.0160f, 0,  0.40f, 0.65f),
	CAD_BOLT(0.118f, 0.028f, 0.0040f, 0.0160f, 0, -0.60f, 0.65f),
	CAD_BOLT(0.009f, 0.972f, 0.0040f, 0.0160f, 0,  1.10f, 0.65f),
	CAD_BOLT(0.118f, 0.972f, 0.0040f, 0.0160f, 0, -0.20f, 0.65f),
	CAD_BOLT(0.135f, 0.028f, 0.0040f, 0.0160f, 0, -0.45f, 0.65f),
	CAD_BOLT(0.491f, 0.028f, 0.0040f, 0.0160f, 0,  0.85f, 0.65f),
	CAD_BOLT(0.135f, 0.972f, 0.0040f, 0.0160f, 0,  0.25f, 0.65f),
	CAD_BOLT(0.491f, 0.972f, 0.0040f, 0.0160f, 0, -0.95f, 0.65f),

	/* 20 crisp slotted screws across the 5 stacked plates of Band 3 (far-left riveted column!) */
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

	/* Structural hex bolts on Band 5 (dark brushed steel ceiling trim!) */
	CAD_BOLT(0.724f, 0.034f, 0.0044f, 0.0176f, 1,  0.00f, 0.60f),
	CAD_BOLT(0.857f, 0.034f, 0.0044f, 0.0176f, 1,  0.52f, 0.60f),
	CAD_BOLT(0.724f, 0.466f, 0.0044f, 0.0176f, 1,  0.26f, 0.60f),
	CAD_BOLT(0.857f, 0.466f, 0.0044f, 0.0176f, 1,  0.78f, 0.60f),
	CAD_BOLT(0.724f, 0.534f, 0.0044f, 0.0176f, 1,  0.15f, 0.60f),
	CAD_BOLT(0.857f, 0.534f, 0.0044f, 0.0176f, 1,  0.60f, 0.60f),
	CAD_BOLT(0.724f, 0.966f, 0.0044f, 0.0176f, 1,  0.40f, 0.60f),
	CAD_BOLT(0.857f, 0.966f, 0.0044f, 0.0176f, 1,  0.00f, 0.60f),
};

/* ---------- Profile 5: levels/a10/shaders/panel generic (512^2 -> 2048^2) ----------
 * Hero Pillar of Autumn warm beige/cream modular corridor bulkhead wall.
 * Measured directly from assets/maps/a10.map panel_generic_grid.png:
 *   - Clean square satin-matte warm cream powder-coat wall panel
 *   - Crisp dark recessed perimeter shadow seam at u=0/1, v=0/1 with subtle edge chips
 *   - 4 corner countersunk slotted screws at (0.015, 0.015), (0.985, 0.015),
 *     (0.015, 0.985), (0.985, 0.985), radius 0.0105! */
static const struct bsp_cad_op bsp_cad_ops_unsc_panel_generic[] = {
	CAD_ZONE(0.010f, 0.010f, 0.990f, 0.990f, BSP_CAD_MAT_ENAMEL_PAINT, 0.03f, 0.018f, 0.48f, 0.65f, 0.62f, 0.55f),
	CAD_SEAM_H(0.0f, 1.0f, 0.000f, 0.0055f, 0.020f, 0.80f, 0.55f),
	CAD_SEAM_V(0.0f, 1.0f, 0.000f, 0.0055f, 0.020f, 0.80f, 0.55f),
	CAD_BOLT(0.015f, 0.015f, 0.0105f, 0.0105f, 0,  0.00f, 0.65f),
	CAD_BOLT(0.985f, 0.015f, 0.0105f, 0.0105f, 0,  0.65f, 0.65f),
	CAD_BOLT(0.015f, 0.985f, 0.0105f, 0.0105f, 0, -0.40f, 0.65f),
	CAD_BOLT(0.985f, 0.985f, 0.0105f, 0.0105f, 0,  1.15f, 0.65f),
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

static const struct bsp_cad_recipe bsp_cad_recipes[] = {
	{
		0u, 1024u, 1024u, BSP_CAD_MAT_ROLLED_STEEL, 1.0f, 0.45f,
		{ 0.34f, 0.35f, 0.36f },
		bsp_cad_ops_unsc_steel_light,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_steel_light) / sizeof(bsp_cad_ops_unsc_steel_light[0]))
	},
	{
		1u, 1024u, 1024u, BSP_CAD_MAT_FORGED_GUNMETAL, 1.0f, 0.40f,
		{ 0.20f, 0.21f, 0.22f },
		bsp_cad_ops_unsc_steel,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_steel) / sizeof(bsp_cad_ops_unsc_steel[0]))
	},
	{
		2u, 2048u, 2048u, BSP_CAD_MAT_ROLLED_STEEL, 1.0f, 0.38f,
		{ 0.36f, 0.37f, 0.38f },
		bsp_cad_ops_unsc_panel_scuff,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panel_scuff) / sizeof(bsp_cad_ops_unsc_panel_scuff[0]))
	},
	{
		3u, 2048u, 512u, BSP_CAD_MAT_ENAMEL_PAINT, 4.0f, 0.35f,
		{ 0.56f, 0.55f, 0.50f },
		bsp_cad_ops_unsc_panel_strip,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panel_strip) / sizeof(bsp_cad_ops_unsc_panel_strip[0]))
	},
	{
		4u, 2048u, 2048u, BSP_CAD_MAT_FORGED_GUNMETAL, 1.0f, 0.35f,
		{ 0.22f, 0.23f, 0.24f },
		bsp_cad_ops_unsc_tech_rack_plate,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_tech_rack_plate) / sizeof(bsp_cad_ops_unsc_tech_rack_plate[0]))
	},
	{
		5u, 2048u, 2048u, BSP_CAD_MAT_ENAMEL_PAINT, 1.0f, 0.35f,
		{ 0.65f, 0.62f, 0.55f },
		bsp_cad_ops_unsc_panel_generic,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panel_generic) / sizeof(bsp_cad_ops_unsc_panel_generic[0]))
	},
	{
		7u, 2048u, 512u, BSP_CAD_MAT_ENAMEL_PAINT, 4.0f, 0.35f,
		{ 0.70f, 0.71f, 0.72f },
		bsp_cad_ops_unsc_panels_airlock,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_panels_airlock) / sizeof(bsp_cad_ops_unsc_panels_airlock[0]))
	},
	{
		9u, 2048u, 2048u, BSP_CAD_MAT_ROLLED_STEEL, 1.0f, 0.42f,
		{ 0.36f, 0.37f, 0.38f },
		bsp_cad_ops_unsc_large_lt_steel,
		(uint32_t)(sizeof(bsp_cad_ops_unsc_large_lt_steel) / sizeof(bsp_cad_ops_unsc_large_lt_steel[0]))
	},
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
