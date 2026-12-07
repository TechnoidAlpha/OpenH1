/*
XGPU_HDR.C

display.hdr's shared half (xgpu_hdr.h): which draws into the HDR back
buffer may go past paper white, and how far (xgpu_hdr_classify, the front
end's: d3d8_device.c), and the GLSL of the tone map and the encoding, which
tools/metal_post_shaders.py and tools/vulkan_post_shaders.py compile for the
backends, so that every backend runs the same curves.

Which draws. A float target clips nothing, so the classification is of the
draws whose blend could take a pixel out of [0, 1] from values in it (no
pixel shader's result is outside it: the NV2A's clamp), from the blend
alone: an add whose two factors are not one and its complement, nor either
zero (an add, an alpha multiply add, a double multiply, a meter's constant
blend), and a subtraction or a factor of one less the destination's colour
(which a pixel past white makes negative). Of those, what the game draws as
light keeps what it adds: its additive effects, plasma, lens flares, the
sun's glare, the dynamic lights and their glows, a sky's additive layers.
What is a surface's look (a double multiply anywhere; in Faithful the
structure's specular light and reflections and glass's and water's; the
fog screens) and everything drawn over the tone mapped view (the HUD, the
menus, screen flashes) stops at paper white, or where the pixel already
was, as the SDR frame has it. The screen effects' passes that cannot blend
past white (a scope's warp and mask, which copy the view through their
target and back) carry the view's light past white through their pixel
stage unclamped (XGPU_HDR_UNCLAMPED). The deliberate glows the game's code names
(halo_hdr_draw_kind: the first-person weapon's displays, meters and
additive parts; the HUD's flashing meters and the motion tracker; the
additive surfaces that are light, which the game draws in [0, 1] though
they stand for light brighter than any surface: a transparent shader the
map gives radiosity power, as a teleporter's field and the light fixtures,
a plasma shader, a light's volume, as a plasma bolt's) are brightened
toward their ceilings and stop there. A surface's pass that adds its
self-illumination to its light (halo_hdr_draw_kind: a model's, a
structure's lightmap pass; a door's panel, a computer's screen) has that
self-illumination brightened past white, toward a lower ceiling than the
lights' (XGPU_HDR_SELF_ILLUMINATION), the rest as the SDR frame has it.
Destination alpha, which
the game reads as a blend factor (the specular passes, the fog screens), is
never let past 1.
*/

#include <stdio.h>

#include "xgpu_backend.h"
#include "xgpu_hdr.h"

/* ---------- the classification */

/* rasterizer.h's _rasterizer_profile_* (the categories halo_hdr_category
gives) */
enum
{
	_category_environment_specular_lightmaps = 12,
	_category_environment_reflection_lightmap_masks,
	_category_environment_reflection_mirrors,
	_category_environment_reflections,
	_category_environment_transparents,
	_category_environment_fog,
	_category_environment_fog_screen,
	_category_water,
	_category_lens_flares = 25,
	_category_screen_effect,
	_category_hud,
	_category_screen_flash,
};

/* a factor as it acts on the alpha channel (the colour's factors take
alpha there) */
static int alpha_factor(int factor)
{
	switch (factor)
	{
	case XGPU_BLEND_SOURCE_COLOR: return XGPU_BLEND_SOURCE_ALPHA;
	case XGPU_BLEND_ONE_MINUS_SOURCE_COLOR: return XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA;
	case XGPU_BLEND_DESTINATION_COLOR: return XGPU_BLEND_DESTINATION_ALPHA;
	case XGPU_BLEND_ONE_MINUS_DESTINATION_COLOR: return XGPU_BLEND_ONE_MINUS_DESTINATION_ALPHA;
	case XGPU_BLEND_CONSTANT_COLOR: return XGPU_BLEND_CONSTANT_ALPHA;
	case XGPU_BLEND_ONE_MINUS_CONSTANT_COLOR: return XGPU_BLEND_ONE_MINUS_CONSTANT_ALPHA;
	default: return factor;
	}
}

/* one less the factor (-1: none of the factors) */
static int complement(int factor)
{
	switch (factor)
	{
	case XGPU_BLEND_ZERO: return XGPU_BLEND_ONE;
	case XGPU_BLEND_ONE: return XGPU_BLEND_ZERO;
	case XGPU_BLEND_SOURCE_COLOR: return XGPU_BLEND_ONE_MINUS_SOURCE_COLOR;
	case XGPU_BLEND_ONE_MINUS_SOURCE_COLOR: return XGPU_BLEND_SOURCE_COLOR;
	case XGPU_BLEND_SOURCE_ALPHA: return XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA;
	case XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA: return XGPU_BLEND_SOURCE_ALPHA;
	case XGPU_BLEND_DESTINATION_ALPHA: return XGPU_BLEND_ONE_MINUS_DESTINATION_ALPHA;
	case XGPU_BLEND_ONE_MINUS_DESTINATION_ALPHA: return XGPU_BLEND_DESTINATION_ALPHA;
	case XGPU_BLEND_DESTINATION_COLOR: return XGPU_BLEND_ONE_MINUS_DESTINATION_COLOR;
	case XGPU_BLEND_ONE_MINUS_DESTINATION_COLOR: return XGPU_BLEND_DESTINATION_COLOR;
	case XGPU_BLEND_CONSTANT_COLOR: return XGPU_BLEND_ONE_MINUS_CONSTANT_COLOR;
	case XGPU_BLEND_ONE_MINUS_CONSTANT_COLOR: return XGPU_BLEND_CONSTANT_COLOR;
	case XGPU_BLEND_CONSTANT_ALPHA: return XGPU_BLEND_ONE_MINUS_CONSTANT_ALPHA;
	case XGPU_BLEND_ONE_MINUS_CONSTANT_ALPHA: return XGPU_BLEND_CONSTANT_ALPHA;
	default: return -1;
	}
}

/* whether a channel (alpha's, or the colour's) can be blended past 1 from
a source and destination in [0, 1]: an add, unless a factor is zero (the
other term is at most 1), the factors are one and its complement (a mix),
or, for alpha, the source is whole and the destination kept by one less
its alpha (the "over" operator: a + d (1 - a)) */
static BOOL overflows(int source, int destination, int operation, BOOL alpha)
{
	if (operation != XGPU_BLEND_ADD || source == XGPU_BLEND_ZERO || destination == XGPU_BLEND_ZERO)
		return FALSE;
	if (alpha)
	{
		source = alpha_factor(source);
		destination = alpha_factor(destination);
		if (source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA)
			return FALSE;
	}
	return complement(source) != destination;
}

/* whether the colour can be blended below 0: a subtraction, or one less
the destination's colour past white */
static BOOL underflows(int source, int destination, int operation)
{
	return operation == XGPU_BLEND_SUBTRACT || operation == XGPU_BLEND_REVERSE_SUBTRACT ||
		source == XGPU_BLEND_ONE_MINUS_DESTINATION_COLOR || destination == XGPU_BLEND_ONE_MINUS_DESTINATION_COLOR;
}

/* a surface's look rather than light: kept under paper white */
static BOOL surface(const struct xgpu_hdr_draw *draw)
{
	BOOL multiply = (draw->blend_source == XGPU_BLEND_DESTINATION_COLOR &&
		draw->blend_destination == XGPU_BLEND_SOURCE_COLOR) ||
		(draw->blend_source == XGPU_BLEND_SOURCE_COLOR && draw->blend_destination == XGPU_BLEND_DESTINATION_COLOR);

	if (multiply || draw->interface)
		return TRUE;
	switch (draw->category)
	{
	case _category_environment_fog:
	case _category_environment_fog_screen:
	case _category_screen_effect:
	case _category_hud:
	case _category_screen_flash:
		return TRUE;
	case _category_environment_specular_lightmaps:
	case _category_environment_reflection_lightmap_masks:
	case _category_environment_reflection_mirrors:
	case _category_environment_reflections:
	case _category_water:
		return draw->mode == XGPU_HDR_MODE_FAITHFUL;
	default:
		return (draw->kind & HALO_HDR_KIND_SPECULAR) && draw->mode == XGPU_HDR_MODE_FAITHFUL;
	}
}

unsigned short xgpu_hdr_classify(const struct xgpu_hdr_draw *draw)
{
	int source = draw->blend ? draw->blend_source : XGPU_BLEND_ONE;
	int destination = draw->blend ? draw->blend_destination : XGPU_BLEND_ZERO;
	int operation = draw->blend ? draw->blend_operation : XGPU_BLEND_ADD;
	BOOL colour = (draw->color_mask & (XGPU_WRITE_RED | XGPU_WRITE_GREEN | XGPU_WRITE_BLUE)) != 0;
	BOOL additive = operation == XGPU_BLEND_ADD && (destination == XGPU_BLEND_ONE ||
		(source == XGPU_BLEND_ONE && destination == XGPU_BLEND_ONE_MINUS_SOURCE_ALPHA));
	BOOL out_of_range = colour && (overflows(source, destination, operation, FALSE) ||
		underflows(source, destination, operation));
	unsigned short hdr = 0;
	int glow = XGPU_HDR_CEILING_NONE;

	/* (the lens flares, added over the tone mapped view as the Xbox added
	them to its 8-bit frame, clipped where they pass the display's white:
	paper white on an SDR display, the lights' ceiling on an HDR one, gained
	by display.hdr_highlight_boost there as an emitter's light is;
	source/rasterizer/rasterizer_lights.c) */
	if (draw->interface && draw->category == _category_lens_flares && colour && additive &&
		!(draw->color_mask & XGPU_WRITE_ALPHA))
	{
		if (draw->sdr_output || source != XGPU_BLEND_SOURCE_ALPHA || destination != XGPU_BLEND_ONE)
			hdr = (unsigned short)(XGPU_HDR_CEILING(XGPU_HDR_CEILING_PAPER_WHITE) |
				XGPU_HDR_BLEND(source, destination, operation));
		else
			hdr = XGPU_HDR_FLARE(draw->boost < 0 ? 0 : draw->boost < XGPU_HDR_BOOST_MOST ? draw->boost :
				XGPU_HDR_BOOST_MOST);
		return hdr;
	}
	if (draw->kind & HALO_HDR_KIND_HUD_GLOW)
		glow = XGPU_HDR_CEILING_HUD;
	/* (the weapon's numbers, its ammunition counter: a lit screen, past
	its other glows) */
	else if ((draw->kind & HALO_HDR_KIND_FIRST_PERSON) && (draw->kind & HALO_HDR_KIND_NUMERIC))
		glow = XGPU_HDR_CEILING_NUMERIC;
	else if ((draw->kind & HALO_HDR_KIND_FIRST_PERSON) && ((draw->kind & HALO_HDR_KIND_METER) || additive))
		glow = XGPU_HDR_CEILING_WEAPON;
	else if ((draw->kind & HALO_HDR_KIND_LIGHT) && additive && !draw->interface)
		glow = XGPU_HDR_CEILING_LIGHT;
	/* (on an SDR display a glow can show nothing past paper white, and its
	expansion would only push what was darker toward white with the rest,
	the tone map then drawing it all white, a light card's pattern lost:
	the 8-bit frame's clip there) */
	if (glow != XGPU_HDR_CEILING_NONE && colour)
		hdr = XGPU_HDR_CEILING(draw->sdr_output ? XGPU_HDR_CEILING_PAPER_WHITE : glow);
	else if (out_of_range && (surface(draw) || underflows(source, destination, operation)))
		hdr = XGPU_HDR_CEILING(XGPU_HDR_CEILING_PAPER_WHITE);
	else if (draw->category == _category_screen_effect && colour)
		return XGPU_HDR_UNCLAMPED;
	if ((draw->color_mask & XGPU_WRITE_ALPHA) && overflows(source, destination, operation, TRUE))
		hdr |= XGPU_HDR_ALPHA_LIMIT;
	if (XGPU_HDR_SHADER_BLENDS(hdr))
		hdr |= XGPU_HDR_BLEND(source, destination, operation);
	/* (a self-illuminated surface's pass: what its own blend leaves past
	white is its own, a ceiling or the alpha limit first) */
	else if ((draw->kind & HALO_HDR_KIND_SELF_ILLUMINATION) && colour && !draw->interface && !draw->sdr_output)
		hdr = XGPU_HDR_SELF_ILLUMINATION(draw->kind >> 8);
	/* (display.hdr_highlight_boost, #1123: a self-illuminated surface's
	pass, and an emitter's additive draw the fixed function blends, gained
	by its level; none of the HUD's or the menus') */
	if (draw->boost > 0 && colour && !draw->interface)
	{
		int level = draw->boost < XGPU_HDR_BOOST_MOST ? draw->boost : XGPU_HDR_BOOST_MOST;

		if (XGPU_HDR_IS_SELF_ILLUMINATED(hdr))
			hdr |= XGPU_HDR_BOOST(level);
		else if (!hdr && additive && (draw->kind & (HALO_HDR_KIND_EMITTER | HALO_HDR_KIND_EMITTER_FIRST_PERSON)))
			hdr = XGPU_HDR_EMITTER(level, draw->kind & HALO_HDR_KIND_EMITTER_FIRST_PERSON ? XGPU_HDR_CEILING_WEAPON :
				XGPU_HDR_CEILING_LIGHT);
	}
	if (draw->dynamic_lights)
		hdr |= XGPU_HDR_LIGHTS;
	return hdr;
}

/* ---------- the shaders' GLSL

The functions both shaders share: the frame's values made linear and
encoded again (sRGB's curve, extended past 1), the shoulder and the
highlights' curve, the tone map (the mode, the peak, the full-frame peak)
and the black lift, the encoding (hdr: paper white, the peak, the
output: xgpu_hdr.h's XGPU_HDR_OUTPUT_*; curve: the SDR curve, its toe
XGPU_HDR_SDR_TOE_START to _END), and the final write's dither (its static
triangular noise of a pixel, and a code dithered to levels), as
xgpu_hdr.h's reference has them. */
const char xgpu_hdr_functions_source[] =
	"const vec3 HDR_LUMA = vec3(0.2126, 0.7152, 0.0722);\n"
	"\n"
	"vec3 hdr_linear(vec3 value)\n"
	"{\n"
	"\tvec3 v = max(value, vec3(0.0));\n"
	"\treturn mix(pow((v + 0.055) / 1.055, vec3(2.4)), v / 12.92, lessThanEqual(v, vec3(0.04045)));\n"
	"}\n"
	"\n"
	"vec3 hdr_encoded(vec3 light)\n"
	"{\n"
	"\tvec3 l = max(light, vec3(0.0));\n"
	"\treturn mix(1.055 * pow(l, vec3(1.0 / 2.4)) - 0.055, l * 12.92, lessThanEqual(l, vec3(0.0031308)));\n"
	"}\n"
	"\n"
	"float hdr_shoulder(float x, float knee, float peak)\n"
	"{\n"
	"\tfloat range = peak - knee;\n"
	"\tif (x <= knee)\n"
	"\t\treturn x;\n"
	"\tif (range <= 0.0)\n"
	"\t\treturn peak;\n"
	"\tfloat t = (x - knee) / range;\n"
	"\treturn knee + range * t / (1.0 + t);\n"
	"}\n"
	"\n"
	"float hdr_highlight(float x, float knee, float peak, float full)\n"
	"{\n"
	"\tif (!(full > knee && full < peak))\n"
	"\t\treturn hdr_shoulder(x, knee, peak);\n"
	"\tif (x <= knee)\n"
	"\t\treturn x;\n"
	"\tfloat body = full - knee, rest = peak - full;\n"
	"\tfloat u = (x - knee) / body, v = (x - knee) / rest;\n"
	"\treturn knee + body * u / (1.0 + u) + rest * v * v / (1.0 + v * v);\n"
	"}\n"
	"\n"
	"vec3 hdr_tone_map(vec3 value, float mode, float peak, float full)\n"
	"{\n"
	"\tvec3 v = max(value, vec3(0.0));\n"
	"\tvec3 light = hdr_linear(v);\n"
	/* (the SDR frame's light: sRGB's curve rises everywhere and is 1 at 1,
	so the curve of the value clamped is the light clamped, without three
	more powers a pixel, the frame's last full-size pass: on an M1 Max a
	third of the GPU's frame was the tone map) */
	"\tvec3 sdr = min(light, vec3(1.0));\n"
	"\tfloat sdr_luminance = dot(sdr, HDR_LUMA);\n"
	"\tfloat luminance = dot(light, HDR_LUMA);\n"
	"\tfloat gain = 1.0, knee = 1.0;\n"
	"\tif (mode > 0.5)\n"
	"\t{\n"
	"\t\tgain = 1.2 * (1.0 + 0.6 * smoothstep(0.5, 1.0, sdr_luminance));\n"
	"\t\tknee = min(1.0, 0.75 * peak);\n"
	"\t}\n"
	"\telse if (luminance <= sdr_luminance)\n"
	"\t\treturn v;\n"
	"\tfloat clipped = smoothstep(1.0, 2.0, max(v.r, max(v.g, v.b)));\n"
	"\tfloat most = max(light.r, max(light.g, light.b)) * gain;\n"
	"\tfloat hue = most > 0.0 ? gain * hdr_highlight(most, knee, peak, full) / most : 0.0;\n"
	"\tfloat brightened = sdr_luminance > 0.0 ? hdr_highlight(gain * luminance / sdr_luminance, knee, peak, full) : 0.0;\n"
	"\treturn hdr_encoded(mix(light * hue, sdr * brightened, clipped));\n"
	"}\n"
	"\n"
	"/* the camera's (xgpu_hdr.h's XGPU_HDR_MODE_CAMERA): its light (the pass's\n"
	"1 the display's reference white, the reference viewing's exposure) tone\n"
	"mapped by a published operator, none of its numbers ours. An SDR frame (a\n"
	"peak of 1): Khronos PBR Neutral (Khronos 3D Formats Working Group, 2024),\n"
	"made for reference white 1.0, base colours exact below its start, a hue-\n"
	"keeping shoulder above, with our materials' Fresnel floor (hdr_neutral).\n"
	"An HDR frame: Gran Turismo 7's (Polyphony Digital,\n"
	"SIGGRAPH 2025, port/third_party/gt7_tone_mapping, ICtCp, its parameters as\n"
	"published), its framebuffer 1.0 100 cd/m^2 and the light here 1 at paper\n"
	"white (paper the paper white's nits), toward the display's peak in nits;\n"
	"below its published range (a target under 250 cd/m^2) the SDR one. The\n"
	"light is times exposure first: 1, or display.rt_auto_exposure's\n"
	"(xgpu_hdr.h's XGPU_HDR_CAMERA_KEY) */\n"
	"/* Khronos PBR Neutral with our materials' Fresnel floor. The spec\n"
	"derives its toe and the start of its compression from the floor every PBR\n"
	"dielectric adds to every pixel, F0 = 0.04: the toe (x - 6.25 x^2 under\n"
	"0.08, else 0.04) takes that floor off, and compression starts at 0.8 -\n"
	"F0. Our compose adds no universal floor (a surface's specular is its Halo\n"
	"shader's own), so with F0 = 0 the spec's derivation gives no toe and\n"
	"compression from 0.8; its shoulder and desaturation (0.15) are the spec's */\n"
	"vec3 hdr_neutral(vec3 color)\n"
	"{\n"
	"\tconst float fresnel_floor = 0.0;\n"
	"\tconst float start = 0.8 - fresnel_floor;\n"
	"\tconst float desaturation = 0.15;\n"
	"\tfloat peak = max(color.r, max(color.g, color.b));\n"
	"\tif (peak < start)\n"
	"\t\treturn color;\n"
	"\tconst float d = 1.0 - start;\n"
	"\tfloat new_peak = 1.0 - d * d / (peak + d - start);\n"
	"\tcolor *= new_peak / peak;\n"
	"\tfloat g = 1.0 - 1.0 / (desaturation * (peak - new_peak) + 1.0);\n"
	"\treturn mix(color, vec3(new_peak), g);\n"
	"}\n"
	"\n"
	"/* GT7's: ST 2084 (framebuffer values, 1.0 100 cd/m^2) */\n"
	"float gt7_pq_inverse(float v)\n"
	"{\n"
	"\tfloat y = max(v, 0.0) * 100.0 / 10000.0;\n"
	"\tfloat ym = pow(y, 0.1593017578125);\n"
	"\treturn exp2(78.84375 * (log2(0.8359375 + 18.8515625 * ym) - log2(1.0 + 18.6875 * ym)));\n"
	"}\n"
	"\n"
	"float gt7_pq(float n)\n"
	"{\n"
	"\tn = clamp(n, 0.0, 1.0);\n"
	"\tfloat np = pow(n, 1.0 / 78.84375);\n"
	"\tfloat l = max(np - 0.8359375, 0.0) / (18.8515625 - 18.6875 * np);\n"
	"\treturn pow(l, 1.0 / 0.1593017578125) * 10000.0 / 100.0;\n"
	"}\n"
	"\n"
	"/* (ITU-T T.302's ICtCp, of linear Rec. 2020) */\n"
	"vec3 gt7_ictcp(vec3 rgb)\n"
	"{\n"
	"\tfloat l = gt7_pq_inverse((rgb.r * 1688.0 + rgb.g * 2146.0 + rgb.b * 262.0) / 4096.0);\n"
	"\tfloat m = gt7_pq_inverse((rgb.r * 683.0 + rgb.g * 2951.0 + rgb.b * 462.0) / 4096.0);\n"
	"\tfloat s = gt7_pq_inverse((rgb.r * 99.0 + rgb.g * 309.0 + rgb.b * 3688.0) / 4096.0);\n"
	"\treturn vec3((2048.0 * l + 2048.0 * m) / 4096.0, (6610.0 * l - 13613.0 * m + 7003.0 * s) / 4096.0,\n"
	"\t\t(17933.0 * l - 17390.0 * m - 543.0 * s) / 4096.0);\n"
	"}\n"
	"\n"
	"vec3 gt7_rgb(vec3 ictcp)\n"
	"{\n"
	"\tfloat l = gt7_pq(ictcp.x + 0.00860904 * ictcp.y + 0.11103 * ictcp.z);\n"
	"\tfloat m = gt7_pq(ictcp.x - 0.00860904 * ictcp.y - 0.11103 * ictcp.z);\n"
	"\tfloat s = gt7_pq(ictcp.x + 0.560031 * ictcp.y - 0.320627 * ictcp.z);\n"
	"\treturn max(vec3(3.43661 * l - 2.50645 * m + 0.0698454 * s, -0.79133 * l + 1.9836 * m - 0.192271 * s,\n"
	"\t\t-0.0259499 * l - 0.0989137 * m + 1.12486 * s), vec3(0.0));\n"
	"}\n"
	"\n"
	"/* GTToneMappingCurveV2 toward target (framebuffer values) */\n"
	"float gt7_curve(float x, float target)\n"
	"{\n"
	"\tconst float alpha = 0.25, mid = 0.538, linear_section = 0.444, toe = 1.280;\n"
	"\tif (x < 0.0)\n"
	"\t\treturn 0.0;\n"
	"\tfloat k = (linear_section - 1.0) / (alpha - 1.0);\n"
	"\tfloat ka = target * linear_section + target * k;\n"
	"\tfloat kb = -target * k * exp(linear_section / k);\n"
	"\tfloat kc = -1.0 / (k * target);\n"
	"\tif (x < linear_section * target)\n"
	"\t{\n"
	"\t\tfloat weight = smoothstep(0.0, mid, x);\n"
	"\t\treturn (1.0 - weight) * mid * pow(x / mid, toe) + weight * x;\n"
	"\t}\n"
	"\treturn ka + kb * exp(x * kc);\n"
	"}\n"
	"\n"
	"/* GT7ToneMapping's applyToneMapping (HDR: its correction 1), of linear\n"
	"Rec. 2020 framebuffer values, toward target */\n"
	"vec3 gt7_tone_map(vec3 rgb, float target)\n"
	"{\n"
	"\tvec3 ucs = gt7_ictcp(rgb);\n"
	"\tvec3 skewed = vec3(gt7_curve(rgb.r, target), gt7_curve(rgb.g, target), gt7_curve(rgb.b, target));\n"
	"\tvec3 skewed_ucs = gt7_ictcp(skewed);\n"
	"\tfloat chroma = 1.0 - smoothstep(0.98, 1.16, ucs.x / gt7_ictcp(vec3(target)).x);\n"
	"\tvec3 scaled = gt7_rgb(vec3(skewed_ucs.x, ucs.y * chroma, ucs.z * chroma));\n"
	"\treturn min(0.4 * skewed + 0.6 * scaled, vec3(target));\n"
	"}\n"
	"\n"
	"vec3 hdr_camera(vec3 value, float peak, float paper, float exposure)\n"
	"{\n"
	"\tvec3 light = hdr_linear(max(value, vec3(0.0))) * exposure;\n"
	"\tfloat target = peak * paper;\n"
	"\tif (!(target >= 250.0))\n"
	"\t\treturn hdr_encoded(hdr_neutral(light));\n"
	"\t/* (Rec. 709 to Rec. 2020 and back, BT.2087's) */\n"
	"\tvec3 wide = mat3(0.627404, 0.069097, 0.016391, 0.329283, 0.919540, 0.088013, 0.043313, 0.011362, 0.895595) * light;\n"
	"\tvec3 mapped = gt7_tone_map(wide * paper / 100.0, target / 100.0) * 100.0 / paper;\n"
	"\t/* (what is outside Rec. 709's gamut clipped: the frame's) */\n"
	"\treturn hdr_encoded(max(mat3(1.660491, -0.124550, -0.018151, -0.587641, 1.132900, -0.100579, -0.072850, -0.008349,\n"
	"\t\t1.118730) * mapped, vec3(0.0)));\n"
	"}\n"
	"\n"
	"vec3 hdr_sdr_light(vec3 value, float curve)\n"
	"{\n"
	"\tvec3 srgb = hdr_linear(value);\n"
	"\tif (curve < 0.5)\n"
	"\t\treturn srgb;\n"
	"\tvec3 v = max(value, vec3(0.0));\n"
	"\treturn mix(pow(v, vec3(2.2)), srgb, smoothstep(vec3(0.1), vec3(0.2), v));\n"
	"}\n"
	"\n"
	"float hdr_noise(vec2 pixel)\n"
	"{\n"
	"\tfloat u = fract(52.9829189 * fract(dot(floor(pixel), vec2(0.06711056, 0.00583715))));\n"
	"\treturn u < 0.5 ? sqrt(2.0 * u) - 1.0 : 1.0 - sqrt(2.0 - 2.0 * u);\n"
	"}\n"
	"\n"
	"vec3 hdr_dither(vec3 code, vec2 pixel, float levels)\n"
	"{\n"
	"\tif (levels <= 0.0)\n"
	"\t\treturn code;\n"
	"\tvec3 room = clamp(min(code, 1.0 - code) * levels + 0.49, 0.0, 1.0);\n"
	"\troom *= vec3(greaterThan(code, vec3(0.0))) * vec3(lessThan(code, vec3(1.0)));\n"
	"\treturn code + hdr_noise(pixel) * room / levels;\n"
	"}\n"
	"\n"
	"vec3 hdr_black(vec3 light, float black)\n"
	"{\n"
	"\tif (!(black > 0.0))\n"
	"\t\treturn light;\n"
	"\tvec3 l = max(light, vec3(0.0));\n"
	"\tvec3 t = 1.0 - l / (4.0 * black);\n"
	"\treturn mix(light, l + black * t * t, lessThan(light, vec3(4.0 * black)));\n"
	"}\n"
	"\n"
	"vec3 hdr_oklab(vec3 c)\n"
	"{\n"
	"\tvec3 lms = mat3(0.4122214708, 0.2119034982, 0.0883024619, 0.5363325363, 0.6806995451, 0.2817188376,\n"
	"\t\t0.0514459929, 0.1073969566, 0.6299787005) * c;\n"
	"\tlms = pow(max(lms, vec3(0.0)), vec3(1.0 / 3.0));\n"
	"\treturn mat3(0.2104542553, 1.9779984951, 0.0259040371, 0.7936177850, -2.4285922050, 0.7827717662,\n"
	"\t\t-0.0040720468, 0.4505937099, -0.8086757660) * lms;\n"
	"}\n"
	"\n"
	"vec3 hdr_linear_of_oklab(vec3 lab)\n"
	"{\n"
	"\tvec3 lms = mat3(1.0, 1.0, 1.0, 0.3963377774, -0.1055613458, -0.0894841775, 0.2158037573, -0.0638541728,\n"
	"\t\t-1.2914855480) * lab;\n"
	"\tlms = lms * lms * lms;\n"
	"\treturn mat3(4.0767416621, -1.2684380046, -0.0041960863, -3.3077115913, 2.6097574011, -0.7034186147,\n"
	"\t\t0.2309699292, -0.3413193965, 1.7076147010) * lms;\n"
	"}\n"
	"\n"
	"mat3 hdr_gamut_matrix(float target)\n"
	"{\n"
	"\tmat3 p3 = mat3(0.822462, 0.033194, 0.017083, 0.177538, 0.966806, 0.072397, 0.0, 0.0, 0.910520);\n"
	"\tmat3 wide = mat3(0.627404, 0.069097, 0.016391, 0.329283, 0.919540, 0.088013, 0.043313, 0.011362, 0.895595);\n"
	"\tmat3 identity = mat3(1.0);\n"
	"\treturn target < 0.0 ? identity + (p3 - identity) * (1.0 + target) : p3 + (wide - p3) * target;\n"
	"}\n"
	"\n"
	"bool hdr_in_gamut(vec3 lab, mat3 to, float peak)\n"
	"{\n"
	"\tvec3 t = to * hdr_linear_of_oklab(lab);\n"
	"\treturn all(greaterThanEqual(t, vec3(-1.0e-5 * peak))) && all(lessThanEqual(t, vec3(peak * (1.0 + 1.0e-5))));\n"
	"}\n"
	"\n"
	"vec3 hdr_gamut(vec3 light, float peak, float white, float target)\n"
	"{\n"
	"\tfloat weight = smoothstep(white, 4.0 * white, max(light.r, max(light.g, light.b)));\n"
	"\tif (!(weight > 0.0))\n"
	"\t\treturn light;\n"
	"\tvec3 lab = hdr_oklab(light);\n"
	"\tif (!(length(lab.yz) >= 1.0e-6))\n"
	"\t\treturn light;\n"
	"\tmat3 to = hdr_gamut_matrix(target);\n"
	"\tfloat low = 1.0, high = 1.0 + 0.5, room = high;\n"
	"\tif (!hdr_in_gamut(vec3(lab.x, lab.yz * high), to, peak))\n"
	"\t{\n"
	"\t\tfor (int step = 0; step < 12; step++)\n"
	"\t\t{\n"
	"\t\t\tfloat middle = 0.5 * (low + high);\n"
	"\t\t\tif (hdr_in_gamut(vec3(lab.x, lab.yz * middle), to, peak))\n"
	"\t\t\t\tlow = middle;\n"
	"\t\t\telse\n"
	"\t\t\t\thigh = middle;\n"
	"\t\t}\n"
	"\t\troom = low;\n"
	"\t}\n"
	"\tfloat scale = hdr_shoulder(1.0 + 0.5 * weight, 1.0 + 0.75 * (room - 1.0), room);\n"
	"\treturn hdr_linear_of_oklab(vec3(lab.x, lab.yz * scale));\n"
	"}\n"
	"\n"
	"vec3 hdr_encode(vec3 value, vec4 hdr, float curve, float black, vec4 gamut)\n"
	"{\n"
	"\tif (hdr.z < 0.5)\n"
	"\t\treturn clamp(value, 0.0, 1.0);\n"
	"\tvec3 light = min(hdr_sdr_light(value, curve) * (hdr.w > 0.0 ? hdr.w : 1.0), vec3(hdr.y));\n"
	"\tif (gamut.x > 0.5)\n"
	"\t\tlight = hdr_gamut(light, hdr.y, max(hdr.w, 1.0), gamut.y);\n"
	"\tlight = hdr_black(light * hdr.x, black);\n"
	"\tif (hdr.z < 2.5)\n"
	"\t\treturn light;\n"
	"\tvec3 wide = mat3(0.627404, 0.069097, 0.016391, 0.329283, 0.919540, 0.088013, 0.043313, 0.011362, 0.895595) * light;\n"
	"\tvec3 p = pow(max(wide, vec3(0.0)), vec3(0.1593017578125));\n"
	"\treturn pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), vec3(78.84375));\n"
	"}\n";

/* the tone map over a window's 3D view, in place: the pixel it draws over
read as the pass's input (Metal's programmable blending), its colour
written (the game's destination alpha kept), its light over the UI's
white (over paper white's: xgpu_hdr_to_ui) */
static const char tone_map_source[] =
	"layout(input_attachment_index = 0, set = 2, binding = 0) uniform subpassInput frame_input;\n"
	"/* the mode, the peak, the UI's white, the full-frame peak */\n"
	"uniform vec4 hdr;\n"
	"/* (the next of the uniforms' block) the camera's: paper white's nits, the\n"
	"exposure (display.rt_auto_exposure's, written by the GPU's meter; 0 as 1) */\n"
	"uniform vec4 window;\n"
	"out vec4 result;\n"
	"\n"
	"void main()\n"
	"{\n"
	"\tvec3 frame = subpassLoad(frame_input).rgb;\n"
	"\t/* (finite: a channel not a number as 0, an infinite one, the half\n"
	"\tfloats' sum past their most, as their most) */\n"
	"\tuvec3 bits = floatBitsToUint(frame);\n"
	"\tbvec3 special = equal(bits & uvec3(0x7f800000u), uvec3(0x7f800000u));\n"
	"\tbvec3 not_number = notEqual(bits & uvec3(0x007fffffu), uvec3(0u));\n"
	"\tbvec3 negative = notEqual(bits & uvec3(0x80000000u), uvec3(0u));\n"
	"\tframe = mix(frame, mix(mix(vec3(65504.0), vec3(-65504.0), negative), vec3(0.0), not_number), special);\n"
	"\tvec3 mapped = hdr.x > 1.5 ? hdr_camera(frame, hdr.y, window.x, window.y > 0.0 ? window.y : 1.0) :\n"
	"\t\thdr_tone_map(frame, hdr.x, hdr.y, hdr.w);\n"
	"\tif (hdr.z > 0.0 && hdr.z != 1.0)\n"
	"\t\tmapped = hdr_encoded(hdr_linear(mapped) / hdr.z);\n"
	"\tresult = vec4(mapped, 1.0);\n"
	"}\n";

/* the frame's last pass, as it is drawn into the display's image (#1108):
the frame scaled over the viewport, encoded for the display (an SDR
output's values curved by display.gamma's power), then dithered to the
output's levels. metrics: the viewport's rectangle (x, y, 1 / width, 1 /
height); bounds: the frame's width and height and the sharp upscale's
whole factors across and down (xgpu_vulkan.c's present_sharp, in one tap:
the frame scaled up by them by nearest, then linearly to the viewport; 1, 1
linearly alone). A frame larger than the viewport (supersampling) by other
than 1 either way is scaled down by its area (#1117): each pixel the mean
of the frame's texels under it, each by how much of it they cover, so that
none is skipped (a linear tap reads 2 of 1.5's or 3's), and the mean of
their light (#1224): each texel's value made linear, the mean encoded
again, as a pixel showing half white and half black shows half the light
(about 74% of its code), not half the code (about 22% of the light), so
that a thin bright detail keeps its brightness (2's too, whose linear tap
would be the mean of the codes); at 1 the one linear tap as before; then
display.color_filter's matrix over its light, where there is one (filter0
to filter2: its rows; filter0.w 1), negative light none. window: the SDR curve (XGPU_HDR_SDR_CURVE_*), the levels
a channel is dithered to (255, 1023; 0 none), the power (1 none), the
display's black (xgpu_hdr_frame.black: 0 none); gamut: display.hdr_gamut
"expanded" (x: 1) and its target (y: xgpu_hdr_frame.gamut_target) */
static const char encode_source[] =
	"uniform sampler2D color_texture;\n"
	"/* the viewport: x, y, 1 / width, 1 / height */\n"
	"uniform vec4 metrics;\n"
	"/* the frame's width and height, the sharp upscale's factors */\n"
	"uniform vec4 bounds;\n"
	"/* paper white, the peak, the output, the UI's white */\n"
	"uniform vec4 hdr;\n"
	"/* the SDR curve, the levels dithered to, display.gamma's power, the\n"
	"display's black */\n"
	"uniform vec4 window;\n"
	"/* display.hdr_gamut: expanded (1), its target */\n"
	"uniform vec4 gamut;\n"
	"/* display.color_filter: its matrix's rows over the frame's light (w of\n"
	"the first 1 where there is one) */\n"
	"uniform vec4 filter0;\n"
	"uniform vec4 filter1;\n"
	"uniform vec4 filter2;\n"
	"out vec4 result;\n"
	"\n"
	"/* the texture coordinates of a point of the viewport (its pixels from\n"
	"its corner): where it falls in the frame scaled up by the factors\n"
	"(between the scaled texels' centres), the two texels of the frame\n"
	"those are, blended only where they differ */\n"
	"vec2 present_position(vec2 at)\n"
	"{\n"
	"\tvec2 t = at * bounds.xy * bounds.zw * metrics.zw - 0.5;\n"
	"\tvec2 j = floor(t);\n"
	"\tvec2 a = floor(j / bounds.zw);\n"
	"\tvec2 b = floor((j + 1.0) / bounds.zw);\n"
	"\treturn (a + 0.5 + (t - j) * vec2(notEqual(a, b))) / bounds.xy;\n"
	"}\n"
	"\n"
	"/* the frame scaled down by its area at a point of the viewport, the\n"
	"frame's pixels to the viewport's each way (ratio): the light of the\n"
	"texels under the pixel's square, each by the part of it they cover (at\n"
	"most 8 each way: a ratio up to 7), encoded again */\n"
	"vec3 present_area(vec2 at, vec2 ratio)\n"
	"{\n"
	"\tvec2 start = (at - 0.5) * ratio, end = (at + 0.5) * ratio;\n"
	"\tivec2 first = ivec2(floor(start)), most = ivec2(bounds.xy) - 1;\n"
	"\tvec3 sum = vec3(0.0);\n"
	"\tfloat total = 0.0;\n"
	"\tfor (int row = 0; row < 8; row++)\n"
	"\t{\n"
	"\t\tfloat y = float(first.y + row);\n"
	"\t\tfloat height = min(end.y, y + 1.0) - max(start.y, y);\n"
	"\t\tif (height <= 0.0)\n"
	"\t\t\tbreak;\n"
	"\t\tfor (int column = 0; column < 8; column++)\n"
	"\t\t{\n"
	"\t\t\tfloat x = float(first.x + column);\n"
	"\t\t\tfloat width = min(end.x, x + 1.0) - max(start.x, x);\n"
	"\t\t\tif (width <= 0.0)\n"
	"\t\t\t\tbreak;\n"
	"\t\t\tivec2 texel = clamp(ivec2(first.x + column, first.y + row), ivec2(0), most);\n"
	"\t\t\tsum += hdr_linear(texelFetch(color_texture, texel, 0).rgb) * (width * height);\n"
	"\t\t\ttotal += width * height;\n"
	"\t\t}\n"
	"\t}\n"
	"\treturn hdr_encoded(sum / max(total, 1e-6));\n"
	"}\n"
	"\n"
	"void main()\n"
	"{\n"
	"\tvec2 at = gl_FragCoord.xy - metrics.xy;\n"
	"\tvec2 ratio = bounds.xy * metrics.zw;\n"
	"\tbvec2 tap = lessThan(ratio, vec2(1.0001));\n"
	"\tvec3 frame = all(tap) ? textureLod(color_texture, present_position(at), 0.0).rgb : present_area(at, max(ratio, 1.0));\n"
	"\tif (filter0.w > 0.5)\n"
	"\t{\n"
	"\t\tvec3 light = hdr_linear(frame);\n"
	"\t\tframe = hdr_encoded(vec3(dot(filter0.xyz, light), dot(filter1.xyz, light), dot(filter2.xyz, light)));\n"
	"\t}\n"
	"\tvec3 code = hdr_encode(frame, hdr, window.x, window.w, gamut);\n"
	"\tif (hdr.z < 0.5 && window.z > 0.0 && window.z != 1.0)\n"
	"\t\tcode = pow(code, vec3(window.z));\n"
	"\tresult = vec4(hdr_dither(code, gl_FragCoord.xy, window.y), 1.0);\n"
	"}\n";

/* ---------- the display */

void xgpu_hdr_display_text(const struct xgpu_hdr_display *display, int kind, char *text, unsigned int size)
{
	float headroom = display->headroom >= 1.0f ? display->headroom : 1.0f;
	float white = display->white_nits > 0.0f ? display->white_nits : XGPU_HDR_REFERENCE_WHITE_NITS;
	int peak = (int)(headroom * white + 0.5f), nits = (int)(white + 0.5f);

	if (!size)
		return;
	if (!display->hdr)
	{
		snprintf(text, size, "%s", kind == XGPU_HDR_DISPLAY_VALUE ? "SDR" :
			kind == XGPU_HDR_DISPLAY_WORDS ? "The display reports no HDR: it shows the game in SDR." :
			"hdr: the display reports no HDR");
		return;
	}
	switch (kind)
	{
	case XGPU_HDR_DISPLAY_VALUE:
		snprintf(text, size, "%d NITS", peak);
		break;
	case XGPU_HDR_DISPLAY_WORDS:
		if (display->white_reported)
			snprintf(text, size, "Display peak %d nits, SDR white %d nits, as the system reports them. Paper white "
				"and UI brightness go no brighter than the peak.", peak, nits);
		else
			snprintf(text, size, "Display peak %d nits. SDR white not reported: using %d nits. Paper white and UI "
				"brightness go no brighter than the peak.", peak, nits);
		break;
	default:
		if (display->white_reported)
			snprintf(text, size, "hdr: display peak %d nits, SDR white %d nits, from the system", peak, nits);
		else
			snprintf(text, size, "hdr: display peak %d nits, SDR white not reported, using %d nits (headroom "
				"%.2f)", peak, nits, (double)headroom);
		break;
	}
}

/* (the generators read them out of this file's text; nothing here draws
with them) */
const char *const xgpu_hdr_programs[2] = { tone_map_source, encode_source };
