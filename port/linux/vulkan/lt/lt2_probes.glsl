// LT2_PROBES.GLSL
//
// lt2, lane G: the probe grid's layout on the GPU (xgpu_vulkan_lt2_movers_grid.h has the same numbers for the CPU)
// and its reading. Included after lt2_common.glsl; the other lanes read the grid only through lt2_movers.glsl's
// lt2_probe_at.
//
// The grid: two nested boxes of probes about the camera (0.5 and 2 world units apart, 64 x 64 x 32 each), each a
// torus in the atlas (a world cell's slot its cell modulo the sides), each probe on the world's lattice (cell *
// spacing): where a probe is never depends on the camera, so a probe's value is the same whenever it is filled. A
// probe: the still light about it as first-order spherical harmonics of radiance (L0, L1: 4 x rgb), whether it is
// in the open (its validity: few of its rays met a back face), and the mean and mean square of its rays' free
// distance (clamped to 3 cells) toward each of the six axes' sides, by which a reader tells whether a point is in its
// view (Chebyshev's bound, as Majercik et al.'s irradiance fields, "Dynamic Diffuse Global Illumination with
// Ray-Traced Irradiance Fields", JCGT 2019, with six directions in place of their octahedral map). Its texels in the
// atlas (LT2_IMAGE_PROBES, RGBA16F): 0 (L0 rgb, validity), 1 to 3 (L1 x, y, z rgb, and in their alphas the floor's
// gain's r, g, b: lt2_probes_fill.comp's lt2_probes_floor, 1 none), 4 to 6 (x, y, z: the mean
// and mean square toward + then -), 7 its rays' record (the bake's mean light at its hits, the lamps' share of its
// light (lt2_probes_fill.comp's lt2_probes_lamp_share: the air's light reads it), the sky's mean radiance, the share
// the bake lit plus 64 times the share not a number). A slot's stamp (the state buffer) names the cell and generation
// it holds; a slot read for another cell is none.

#ifndef LT2_PROBES_GLSL
#define LT2_PROBES_GLSL

#define LT2_PROBES_SIDE ivec3(64, 64, 32)
#define LT2_PROBES_CASCADES 2
#define LT2_PROBES_PER_CASCADE 131072u
#define LT2_PROBES_TEXELS 8
#define LT2_PROBES_HEADER_WORDS 64u
#define LT2_PROBES_STAMPS_AT LT2_PROBES_HEADER_WORDS
#define LT2_PROBES_FILL_AT (LT2_PROBES_STAMPS_AT + 2u * uint(LT2_PROBES_CASCADES) * LT2_PROBES_PER_CASCADE)
#define LT2_PROBES_FILL_MOST 2048u
#define LT2_PROBES_ENTRY_CASCADE_SHIFT 20
// the buffers: the world AO's block as the window has it (its proxies), and the grid's state
#define LT2_MOVERS_PROXIES LT2_BUFFER_OWN_MOVERS
#define LT2_PROBES_STATE (LT2_BUFFER_OWN_MOVERS + 1)
// the free distances' clamp, in cells
#define LT2_PROBES_DEPTH_CELLS 3.0
// a probe's place in its cell: off the lattice's planes, which floors and walls are often on
#define LT2_PROBES_OFFSET vec3(0.13, 0.17, 0.11)
#define LT2_PROBES_Y0 0.282095
#define LT2_PROBES_Y1 0.488603

// the lane's row (xgpu_vulkan_lt2_movers.c): x 1 where the grid is read (the bake whole, the grid placed), y the
// generation
bool lt2_probes_live()
{
    return pass.lane[LT2_LANE_MOVERS].x != 0u;
}

uint lt2_probes_generation()
{
    return pass.lane[LT2_LANE_MOVERS].y;
}

ivec3 lt2_probes_origin(int cascade)
{
    uint at = uint(cascade) * 4u;
    return ivec3(lt2_buffers[LT2_PROBES_STATE].words[at], lt2_buffers[LT2_PROBES_STATE].words[at + 1u],
        lt2_buffers[LT2_PROBES_STATE].words[at + 2u]);
}

float lt2_probes_spacing(int cascade)
{
    return uintBitsToFloat(lt2_buffers[LT2_PROBES_STATE].words[uint(cascade) * 4u + 3u]);
}

uint lt2_probes_slot(ivec3 cell)
{
    ivec3 m = cell & (LT2_PROBES_SIDE - 1);
    return uint(m.x + LT2_PROBES_SIDE.x * (m.y + LT2_PROBES_SIDE.y * m.z));
}

// the cell a slot holds in its box now
ivec3 lt2_probes_cell(int cascade, uint slot)
{
    ivec3 local = ivec3(int(slot % 64u), int(slot / 64u % 64u), int(slot / 4096u));
    ivec3 origin = lt2_probes_origin(cascade);
    return origin + ((local - origin) & (LT2_PROBES_SIDE - 1));
}

uvec2 lt2_probes_key(ivec3 cell, uint generation)
{
    uvec3 c = uvec3(cell) & 0xffffu;
    return uvec2(c.x | (c.y << 16), c.z | ((generation & 0xffffu) << 16));
}

uint lt2_probes_stamp_at(int cascade, uint slot)
{
    return LT2_PROBES_STAMPS_AT + (uint(cascade) * LT2_PROBES_PER_CASCADE + slot) * 2u;
}

vec3 lt2_probes_place(ivec3 cell, float spacing)
{
    return (vec3(cell) + LT2_PROBES_OFFSET) * spacing;
}

ivec2 lt2_probes_texel(int cascade, uint slot, int k)
{
    return ivec2(int(slot % 64u) * LT2_PROBES_TEXELS + k,
        int(slot / 64u) + LT2_PROBES_SIDE.y * LT2_PROBES_SIDE.z * cascade);
}

// a probe's still light for a receiver facing n, E / pi: the harmonics' clamped-cosine convolution (Ramamoorthi and
// Hanrahan 2001: pi, 2 pi / 3), over pi
vec3 lt2_probes_light(vec3 l0, vec3 lx, vec3 ly, vec3 lz, vec3 n)
{
    return max(LT2_PROBES_Y0 * l0 + (2.0 / 3.0) * LT2_PROBES_Y1 * (lx * n.x + ly * n.y + lz * n.z), vec3(0.0));
}

// a probe's harmonics, or a blend of probes'
struct Lt2Harmonics
{
    vec3 l0, lx, ly, lz;
};

Lt2Harmonics lt2_harmonics_mix(Lt2Harmonics a, Lt2Harmonics b, float t)
{
    return Lt2Harmonics(mix(a.l0, b.l0, t), mix(a.lx, b.lx, t), mix(a.ly, b.ly, t), mix(a.lz, b.lz, t));
}

vec3 lt2_harmonics_light(Lt2Harmonics h, vec3 n)
{
    return lt2_probes_light(h.l0, h.lx, h.ly, h.lz, n);
}

// the light's dominant direction (unit, toward it: the harmonics' first band by luminance) and its share of the light
// (0 the same from every side, 1 all of it from one direction: a single light's first band is Y1 / Y0 times its
// zeroth's) in w; w 0 where there is no light
vec4 lt2_harmonics_direction(Lt2Harmonics h)
{
    const vec3 luminance = vec3(0.2126, 0.7152, 0.0722);
    vec3 band = vec3(dot(h.lx, luminance), dot(h.ly, luminance), dot(h.lz, luminance));
    float zeroth = dot(h.l0, luminance), length_band = length(band);
    if (!(zeroth > 1.0e-6) || !(length_band > 1.0e-6))
        return vec4(0.0, 0.0, 1.0, 0.0);
    float share = (length_band / LT2_PROBES_Y1) / (zeroth / LT2_PROBES_Y0);
    return vec4(band / length_band, clamp(share, 0.0, 1.0));
}

// the receiver's own body, for a moving object's pixel (lane G's R, lt2_movers_shapes.glsl): the grid's probes never see
// the objects that move, so a probe inside the receiver's own body holds the light of the space the body fills (d40's
// engine pistons: the pit each stands in, read through it), not light its surface can receive; lt2_probes_cascade_as
// passes over those, and adds the weights it would have given every probe (all) and those it kept (kept): kept over
// all is how much of the light about the point the grid can tell. Each body a box (centre, its unit axes, half
// extents) or, its extents' x negative, a capsule (a in the centre's place, b in the axes' first column, the radius
// the extents' y). None unless a caller sets them (and clears the sums)
#define LT2_PROBES_BODIES 4
int lt2_probes_body_count = 0;
float lt2_probes_body_all = 0.0, lt2_probes_body_kept = 0.0;
vec3 lt2_probes_body_centre[LT2_PROBES_BODIES];
mat3 lt2_probes_body_axes[LT2_PROBES_BODIES];
vec3 lt2_probes_body_extents[LT2_PROBES_BODIES];

bool lt2_probes_in_body(vec3 x)
{
    for (int k = 0; k < lt2_probes_body_count; k++)
    {
        vec3 e = lt2_probes_body_extents[k];
        if (e.x >= 0.0)
        {
            vec3 local = abs(transpose(lt2_probes_body_axes[k]) * (x - lt2_probes_body_centre[k]));
            if (all(lessThan(local, e)))
                return true;
        }
        else
        {
            vec3 a = lt2_probes_body_centre[k], ba = lt2_probes_body_axes[k][0] - a, pa = x - a;
            float h = dot(ba, ba) > 0.0 ? clamp(dot(pa, ba) / dot(ba, ba), 0.0, 1.0) : 0.0;
            if (length(pa - ba * h) < e.y)
                return true;
        }
    }
    return false;
}

// how far inside a cascade's box the point p, for a receiver of normal n, is: 0 within its outermost cell, 1 from
// four cells in, between them linearly (lt2_probes_cascade_as's weight, where it finds probes; 0 outside the box)
float lt2_probes_inside(int cascade, vec3 p, vec3 n)
{
    float s = lt2_probes_spacing(cascade);
    if (!(s > 0.0))
        return 0.0;
    ivec3 origin = lt2_probes_origin(cascade);
    vec3 q = (p + n * (0.25 * s)) / s - LT2_PROBES_OFFSET;
    vec3 inside = min(q - vec3(origin), vec3(origin + LT2_PROBES_SIDE - 1) - q);
    return clamp((min(inside.x, min(inside.y, inside.z)) - 1.0) / 3.0, 0.0, 1.0);
}

// the still light at p (a receiver of normal n) from one cascade's 8 probes about it, weighted by where they are,
// whether they are filled and in the open, which side of the receiver they are on and whether p is in their view.
// weight: the cascades' blend (1 well inside the box, falling to 0 over its last cells); false where p is outside
// the box or no probe about it counts. held: each probe's harmonics times its floor's gain (an object's light, held to
// the lightmap under it as the game's object lighting is), else as filled (the air's, the reflections')
// (lamps: the luminance of the lamps' part of h's L0, each probe's by its share, texel 7's g)
bool lt2_probes_cascade_lamps(int cascade, vec3 p, vec3 n, bool held, out Lt2Harmonics h, out float weight,
    out float lamps)
{
    h = Lt2Harmonics(vec3(0.0), vec3(0.0), vec3(0.0), vec3(0.0));
    weight = 0.0;
    lamps = 0.0;
    float s = lt2_probes_spacing(cascade);
    if (!(s > 0.0))
        return false;
    ivec3 origin = lt2_probes_origin(cascade);
    // (a bias off the surface along its normal: the probes behind a wall the receiver stands at are not in view)
    vec3 biased = p + n * (0.25 * s);
    vec3 q = biased / s - LT2_PROBES_OFFSET;
    ivec3 base = ivec3(floor(q));
    if (any(lessThan(base, origin)) || any(greaterThan(base + 1, origin + LT2_PROBES_SIDE - 1)))
        return false;
    vec3 f = q - vec3(base);
    weight = lt2_probes_inside(cascade, p, n);
    uint generation = lt2_probes_generation();
    Lt2Harmonics sum = h;
    float total = 0.0, lamp_sum = 0.0;
    for (int corner = 0; corner < 8; corner++)
    {
        ivec3 step = ivec3(corner & 1, (corner >> 1) & 1, corner >> 2);
        ivec3 cell = base + step;
        uint slot = lt2_probes_slot(cell);
        uint stamp = lt2_probes_stamp_at(cascade, slot);
        uvec2 key = lt2_probes_key(cell, generation);
        if (lt2_buffers[LT2_PROBES_STATE].words[stamp] != key.x ||
            lt2_buffers[LT2_PROBES_STATE].words[stamp + 1u] != key.y)
            continue;
        vec4 t0 = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 0));
        if (!(t0.a > 0.0))
            continue;
        vec3 probe = lt2_probes_place(cell, s);
        vec3 trilinear = mix(vec3(1.0) - f, f, vec3(step));
        // (the probes behind the receiver's surface count less: DDGI's wrapped cosine)
        vec3 to = probe - p;
        float wrap = (dot(normalize(to + n * 1.0e-4), n) + 1.0) * 0.5;
        float side = wrap * wrap + 0.2;
        // (p in the probe's view: its free distance toward p, the six sides' blended by the direction's squares)
        vec3 v = biased - probe;
        float r = length(v);
        vec3 u = r > 1.0e-5 ? v / r : vec3(0.0, 0.0, 1.0), u2 = u * u;
        vec4 dx = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 4));
        vec4 dy = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 5));
        vec4 dz = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 6));
        vec2 mx = u.x >= 0.0 ? dx.xy : dx.zw, my = u.y >= 0.0 ? dy.xy : dy.zw, mz = u.z >= 0.0 ? dz.xy : dz.zw;
        vec2 m = (mx * u2.x + my * u2.y + mz * u2.z) * s;
        m.y *= s;
        float seen = 1.0;
        if (r > m.x)
        {
            float variance = max(m.y - m.x * m.x, 0.0025 * s * s), d = r - m.x;
            seen = variance / (variance + d * d);
            seen = seen * seen * seen;
        }
        float w = side * max(seen, 1.0e-3) * t0.a;
        // (DDGI's: a weight under 0.2 crushed, so that what is out of view falls away; then where it is)
        if (w < 0.2)
            w = w * w * w * 25.0;
        w *= trilinear.x * trilinear.y * trilinear.z;
        if (lt2_probes_body_count > 0)
        {
            lt2_probes_body_all += w * weight;
            if (lt2_probes_in_body(probe))
                continue;
            lt2_probes_body_kept += w * weight;
        }
        vec4 tx = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 1));
        vec4 ty = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 2));
        vec4 tz = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 3));
        vec3 gain = held && tx.a > 0.0 && ty.a > 0.0 && tz.a > 0.0 ? vec3(tx.a, ty.a, tz.a) : vec3(1.0);
        vec3 lx = tx.rgb * gain, ly = ty.rgb * gain, lz = tz.rgb * gain;
        sum.l0 += w * t0.rgb * gain;
        lamp_sum += w * dot(t0.rgb * gain, vec3(0.2126, 0.7152, 0.0722)) *
            clamp(lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(cascade, slot, 7)).g, 0.0, 1.0);
        sum.lx += w * lx;
        sum.ly += w * ly;
        sum.lz += w * lz;
        total += w;
    }
    if (!(total > 1.0e-6))
    {
        weight = 0.0;
        return false;
    }
    h = Lt2Harmonics(sum.l0 / total, sum.lx / total, sum.ly / total, sum.lz / total);
    lamps = lamp_sum / total;
    return true;
}

bool lt2_probes_cascade_as(int cascade, vec3 p, vec3 n, bool held, out Lt2Harmonics h, out float weight)
{
    float lamps;
    return lt2_probes_cascade_lamps(cascade, p, n, held, h, weight, lamps);
}

bool lt2_probes_cascade(int cascade, vec3 p, vec3 n, out Lt2Harmonics h, out float weight)
{
    return lt2_probes_cascade_as(cascade, p, n, false, h, weight);
}

// (HALO_LT2_MOVERS_DEBUG's view of the finer cascade about p: magenta the grid not read; else r 1 inside the box, g
// the share of the 8 probes whose stamps are their cells', b the share of those with a validity)
vec3 lt2_probes_debug(vec3 p, vec3 n)
{
    if (!lt2_probes_live())
        return vec3(1.0, 0.0, 1.0);
    float s = lt2_probes_spacing(0);
    ivec3 origin = lt2_probes_origin(0);
    vec3 q = (p + n * (0.25 * s)) / s - LT2_PROBES_OFFSET;
    ivec3 base = ivec3(floor(q));
    if (!(s > 0.0) || any(lessThan(base, origin)) || any(greaterThan(base + 1, origin + LT2_PROBES_SIDE - 1)))
        return vec3(0.0, 0.0, 0.0);
    float matched = 0.0, valid = 0.0;
    for (int corner = 0; corner < 8; corner++)
    {
        ivec3 cell = base + ivec3(corner & 1, (corner >> 1) & 1, corner >> 2);
        uint slot = lt2_probes_slot(cell), stamp = lt2_probes_stamp_at(0, slot);
        uvec2 key = lt2_probes_key(cell, lt2_probes_generation());
        if (lt2_buffers[LT2_PROBES_STATE].words[stamp] != key.x ||
            lt2_buffers[LT2_PROBES_STATE].words[stamp + 1u] != key.y)
            continue;
        matched += 1.0;
        if (lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(0, slot, 0)).a > 0.0)
            valid += 1.0;
    }
    return vec3(1.0, matched / 8.0, matched > 0.0 ? valid / matched : 0.0);
}

// (HALO_LT2_MOVERS_DEBUG=2: the nearest probe's record of its rays (texel 7), each 1 past 0.05: r the bake's mean light
// at its hits (E / pi), g the lamps' share of its light, b the sky's mean radiance where they left; =3: its zeroth
// band, x 4)
vec3 lt2_probes_debug_probe(vec3 p, int mode)
{
    if (!lt2_probes_live())
        return vec3(1.0, 0.0, 1.0);
    float s = lt2_probes_spacing(0);
    ivec3 cell = ivec3(floor(p / s - LT2_PROBES_OFFSET + 0.5));
    uint slot = lt2_probes_slot(cell);
    vec4 t = lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(0, slot, mode == 2 ? 7 : 0));
    return mode == 2 ? step(vec3(0.05), t.rgb) : t.rgb * 4.0;
}

// (the nearest probe's texel 7, its rays' record)
vec4 lt2_probes_debug_record(vec3 p)
{
    float s = lt2_probes_spacing(0);
    ivec3 cell = ivec3(floor(p / s - LT2_PROBES_OFFSET + 0.5));
    return lt2_fetch(LT2_IMAGE_PROBES, lt2_probes_texel(0, lt2_probes_slot(cell), 7));
}

// (HALO_LT2_MOVERS_DEBUG=4: a value as a colour by its decade: blue under 0.01, green to 0.1, yellow to 1, red past)
vec3 lt2_probes_decade(float v)
{
    return v < 0.01 ? vec3(0.0, 0.0, 1.0) : v < 0.1 ? vec3(0.0, 1.0, 0.0) : v < 1.0 ? vec3(1.0, 1.0, 0.0) :
        vec3(1.0, 0.0, 0.0);
}

#endif
