// The sky map (xgpu_vulkan_lt_sky.c, lt/sky.glsl): the sky the game draws (render_sky.c's model, its draws drawn again
// into a cube's six faces about the camera, side by side 3 x 2: xgpu_vulkan_stream.c's sky_capture) made into the
// map the pass reads: an equal-area octahedral map of its radiance, the pyramid of its luminance, the alias tables
// that sample it and the second-order spherical harmonics of its radiance. Four draws, each reading the one before's:
//   MAP     (the faces) -> level 0's radiance (rgb; the host's pipeline writes no alpha, and nothing outside level 0
//           is drawn): each texel the mean of SUB x SUB directions over it of the faces' colour, decoded from Halo's
//           gamma (its framebuffer's 1 / 2.2, as the pass reads every picture: the light a white surface shows, the
//           units of the lightmap's pages and of the sky tag's lights, #1559). Every frame the sky is drawn, into the
//           map itself: what a direction returns is always this frame's sky
//   LOW     (the map's level 0 radiance) -> level 0 again with its luminance, and levels 1 to 4, each texel the mean
//           of its block of level 0 (the tables' snapshot of the sky: everything after is made from it)
//   HIGH    (LOW's)    -> LOW's again, levels 5 to SKY_LEVELS from level 4, the harmonics from level 4, and below
//           the map each texel's sweep sums in its block (leaf_sums)
//   TABLE   (HIGH's)   -> HIGH's above the map; below it the alias tables (lt/sky.glsl's sky_leaf_entry and
//           sky_block_entry), from the sums
// LOW, HIGH and TABLE (the tables' stages) run one a frame (xgpu_vulkan_lt_sky.c), each from the one before's image,
// so the map's tables (everything but level 0's rgb) are one snapshot's, made whole by TABLE at once.
// Everything LOW, HIGH and TABLE make is a function of the snapshot's level 0 and whether the sky is a light, so where
// this frame's level 0 is, bit for bit, the snapshot the map's tables were made from (with the same light) they are
// the tables the stages would make: SAME (the map's level 0, this frame's radiance with the tables' luminance, and the
// snapshot's, kept in the work image) tells whether any texel differs, into a single texel, and LOW, HIGH and TABLE,
// where told to watch it (control.w), draw nothing (their targets keep what they hold) where it says none did
// The layout (lt/sky.glsl's): level 0 at x 0 to SKY_SIZE - 1, level k at x 2 SKY_SIZE - 2 (SKY_SIZE >> k), y 0; rgb
// the mean radiance, a its luminance; the harmonics' nine at y SKY_SH_ROW, x SKY_SIZE + i (the first's a 1 where the
// sky is a light); the alias tables in rows SKY_SIZE on. Where the sky is no light (control.y 0) HIGH leaves the top
// level and the harmonics zeros (lt/sky.glsl's sky_lit false), and HIGH and TABLE the rows below the map.
//
// The alias tables (lt/sky.glsl's sky_sample: a block of level SKY_TABLE_LEVEL by the blocks' table, then a texel
// in it by the block's), each the exact distribution of its n weights v_i, by Walker's alias method in the order of
// Huebschle-Schneider and Sanders' sweep (Parallel Weighted Random Sampling, 2022), each bucket's entry computed on
// its own from prefix sums. With w_i = v_i / mean(v) (sum n), bucket i a light where w_i <= 1 (deficit 1 - w_i), a
// heavy where w_i > 1 (surplus w_i - 1), each in index order: D the lights' deficits summed through i, S the heavies'
// surpluses, H the heavies counted. The sweep gives each light, in turn, to the current heavy while that heavy's
// residual (1 + S_m - the deficits given out so far) exceeds 1; a heavy whose residual is at most 1 keeps it as its own
// bucket's chance and takes the rest from the next heavy. So, in closed form:
//   light i: keeps w_i; alias the first heavy j with S(j) > D(i - 1) (the deficits before it)
//   heavy i (S(i) = S_m): keeps 1 + S_m - X, X the lights' deficits through the first light whose D reaches S_m (all
//            of them where none does); alias the next heavy (the first with H > H(i))
// Heavy m's mass is then its own 1 + S_m - X_m, the deficits of the lights it is the alias of, X_m - X_{m-1}, and
// the previous heavy's rest, X_{m-1} - S_{m-1}: 1 + S_m - S_{m-1} = w_m, and a light's is its w_i: the distribution
// v_i / sum(v), exact up to the sums' float rounding (~1e-4 of a bucket at n 1024). The sweep's leftovers, where
// rounding leaves a light no heavy past D or the last heavy no next one, keep themselves whole (rounding's size).
#version 460
#extension GL_GOOGLE_include_directive : require

#include "sky.glsl"

layout(set = 0, binding = 1, std140) uniform Pass
{
    // x the draw (SKY_DRAW_*), y whether the sky is a light, z SAME's step (0 the two level 0s: the map's and the
    // snapshot's, else its own last step's), w whether LOW, HIGH and TABLE watch SAME's texel (second's (0, 0)):
    // nothing drawn where it is 0
    ivec4 control;
    // each face's right, up and forward in the world (xgpu_vulkan_stream.c's sky_face_views)
    vec4 basis[6][3];
} pass;

layout(set = 1, binding = 0) uniform sampler2D source;
// (SAME's first step: the tables' snapshot, its level 0; LOW, HIGH and TABLE watching: SAME's texel)
layout(set = 1, binding = 1) uniform sampler2D second;

layout(location = 0) out vec4 result;

#define SKY_DRAW_MAP 0
#define SKY_DRAW_LOW 1
#define SKY_DRAW_HIGH 2
#define SKY_DRAW_COPY 3
#define SKY_DRAW_TABLE 4
#define SKY_DRAW_SAME 5
#define SKY_DRAW_MAP_HR 6
// (SAME's block a texel of its target reduces, a side: 512 = 8^3, so three steps to one texel)
#define SAME_BLOCK 8
// (the directions a map texel averages, a side)
#define SUB 3
// (the level the harmonics are summed over, and the last LOW makes)
#define SH_LEVEL 4

// the faces' colour along d, linear (and transmittance alpha from sky.atlas)
vec4 face_colour_rgba(vec3 d)
{
    int face_size = textureSize(source, 0).y / 2;
    vec3 a = abs(d);
    int face = a.x >= a.y && a.x >= a.z ? (d.x >= 0.0 ? 0 : 1) : a.y >= a.z ? (d.y >= 0.0 ? 2 : 3) :
        (d.z >= 0.0 ? 4 : 5);
    vec3 r = pass.basis[face][0].xyz, u = pass.basis[face][1].xyz, f = pass.basis[face][2].xyz;
    // (the face's tangents: x right, y up; its rows from the top, as the game's screen has them)
    vec2 ndc = vec2(dot(r, d), dot(u, d)) / dot(f, d);
    ivec2 texel = clamp(ivec2(floor((vec2(ndc.x, -ndc.y) * 0.5 + 0.5) * float(face_size))), ivec2(0),
        ivec2(face_size - 1));
    vec4 colour = texelFetch(source, texel + ivec2(face % 3, face / 3) * face_size, 0);
    return vec4(pow(max(colour.rgb, vec3(0.0)), vec3(2.2)), clamp(colour.a, 0.0, 1.0));
}

// the faces' colour along d, linear
vec3 face_colour(vec3 d)
{
    return face_colour_rgba(d).rgb;
}

// LOW: level 0's texel t of the map, its radiance (MAP's, this frame's) and that radiance's luminance (the map's own
// alpha is its tables' snapshot's: MAP writes rgb alone). One expression, so the snapshot's level 0 and the means of
// it agree
vec4 radiance_texel(ivec2 t)
{
    vec3 c = texelFetch(source, t, 0).rgb;
    precise float l = sky_luminance(c);
    return vec4(c, l);
}

// the mean of a block of level `from` (side texels of it a side), at its texel `corner` (level 0's: LOW's, from the
// radiance)
vec4 level_mean(int from, ivec2 corner, int side)
{
    vec4 sum = vec4(0.0);
    for (int y = 0; y < side; y++)
        for (int x = 0; x < side; x++)
            sum += from == 0 ? radiance_texel(corner + ivec2(x, y)) :
                texelFetch(source, sky_level_texel(from, corner + ivec2(x, y)), 0);
    return sum / float(side * side);
}

// which level a texel of the layout is (-1 none) and its texel in it
int level_of(ivec2 p, out ivec2 at)
{
    at = p;
    if (p.x < SKY_SIZE)
        return 0;
    for (int level = 1; level <= SKY_LEVELS; level++)
    {
        int side = SKY_SIZE >> level, x0 = 2 * SKY_SIZE - 2 * side;
        if (p.x >= x0 && p.x < x0 + side)
        {
            at = ivec2(p.x - x0, p.y);
            return p.y < side ? level : -1;
        }
    }
    return -1;
}

// ---------- the alias tables (above)
// a texel's index in its block, row by row, and back
int leaf_index(ivec2 t)
{
    ivec2 l = t & (SKY_BLOCK - 1);
    return l.y * SKY_BLOCK + l.x;
}

ivec2 leaf_of(ivec2 b, int i)
{
    return b * SKY_BLOCK + ivec2(i % SKY_BLOCK, i / SKY_BLOCK);
}

// a block's mean luminance (level SKY_TABLE_LEVEL's), a texel's weight in its block, a block's in the map (the top
// level's mean): one expression each, for the sums and the entries alike (precise: no draw nor walk computes them
// otherwise, so they class a bucket the same in each)
float block_mean(ivec2 b)
{
    return texelFetch(source, sky_level_texel(SKY_TABLE_LEVEL, b), 0).a;
}

float leaf_weight(ivec2 b, int i, float mean)
{
    precise float w = texelFetch(source, leaf_of(b, i), 0).a / mean;
    return w;
}

float block_weight(int i, float root)
{
    precise float w = block_mean(ivec2(i % SKY_BLOCKS, i / SKY_BLOCKS)) / root;
    return w;
}

// the sweep sums (D, S, H) with bucket weight w added (precise: every walk adds the same floats in the same order)
vec3 sweep_add(vec3 sums, float w)
{
    precise vec3 next = sums;
    if (w <= 1.0)
        next.x = sums.x + (1.0 - w);
    else
    {
        next.y = sums.y + (w - 1.0);
        next.z = sums.z + 1.0;
    }
    return next;
}

// HIGH: texel t's sweep sums through it in its block (zeros where the block is black: its table is never drawn)
vec4 leaf_sums(ivec2 t)
{
    ivec2 b = t >> SKY_TABLE_LEVEL;
    float mean = block_mean(b);
    precise vec3 sums = vec3(0.0);
    if (!(mean > 0.0))
        return vec4(0.0);
    for (int k = 0, i = leaf_index(t); k <= i; k++)
        sums = sweep_add(sums, leaf_weight(b, k, mean));
    return vec4(sums, 0.0);
}

// TABLE: block b's texel k's sums (HIGH's)
vec3 leaf_sum(ivec2 b, int k)
{
    return texelFetch(source, sky_leaf_entry(leaf_of(b, k)), 0).xyz;
}

// the first of block b's texels whose sum c is past x (above it; or at least it, reach), SKY_BLOCK^2 if none (the
// sums do not fall: a binary search)
int leaf_first(ivec2 b, int c, float x, bool reach)
{
    int low = 0, high = SKY_BLOCK * SKY_BLOCK;
    while (low < high)
    {
        int middle = (low + high) / 2;
        float v = leaf_sum(b, middle)[c];
        if (reach ? v >= x : v > x)
            high = middle;
        else
            low = middle + 1;
    }
    return low;
}

// TABLE: texel t's entry in its block's table
vec4 leaf_entry(ivec2 t)
{
    ivec2 b = t >> SKY_TABLE_LEVEL;
    int i = leaf_index(t), n = SKY_BLOCK * SKY_BLOCK, j;
    float mean = block_mean(b), leaf = texelFetch(source, t, 0).a, keep;
    if (!(mean > 0.0))
        return vec4(1.0, float(i), leaf, leaf);
    float w = leaf_weight(b, i, mean);
    vec3 sums = leaf_sum(b, i);
    if (w <= 1.0)
    {
        keep = w;
        j = leaf_first(b, 1, i > 0 ? leaf_sum(b, i - 1).x : 0.0, false);
    }
    else
    {
        int x = leaf_first(b, 0, sums.y, true);
        // (a chance: float rounding's edges)
        keep = clamp(1.0 + sums.y - leaf_sum(b, min(x, n - 1)).x, 0.0, 1.0);
        j = leaf_first(b, 2, sums.z, false);
    }
    if (j >= n)
        return vec4(1.0, float(i), leaf, leaf);
    return vec4(keep, float(j), leaf, texelFetch(source, leaf_of(b, j), 0).a);
}

// TABLE: block b's entry in the blocks' table (SKY_BLOCKS^2 of them: its sums walked, twice, in the entry itself)
vec4 block_entry(ivec2 b)
{
    int i = b.y * SKY_BLOCKS + b.x, n = SKY_BLOCKS * SKY_BLOCKS, j = n;
    float root = texelFetch(source, sky_level_texel(SKY_LEVELS, ivec2(0)), 0).a;
    if (!(root > 0.0))
        return vec4(1.0, float(i), 0.0, 0.0);
    precise vec3 sums = vec3(0.0);
    for (int k = 0; k < i; k++)
        sums = sweep_add(sums, block_weight(k, root));
    float w = block_weight(i, root), before = sums.x, keep;
    sums = sweep_add(sums, w);
    precise vec3 walk = vec3(0.0);
    if (w <= 1.0)
    {
        keep = w;
        for (int k = 0; k < n; k++)
        {
            walk = sweep_add(walk, block_weight(k, root));
            if (walk.y > before)
            {
                j = k;
                break;
            }
        }
    }
    else
    {
        bool reached = false;
        float covered = 0.0;
        for (int k = 0; k < n && !(reached && j < n); k++)
        {
            walk = sweep_add(walk, block_weight(k, root));
            if (!reached && walk.x >= sums.y)
            {
                reached = true;
                covered = walk.x;
            }
            if (j == n && walk.z > sums.z)
                j = k;
        }
        // (a chance: float rounding's edges)
        keep = clamp(1.0 + sums.y - (reached ? covered : walk.x), 0.0, 1.0);
    }
    return j >= n ? vec4(1.0, float(i), 0.0, 0.0) : vec4(keep, float(j), 0.0, 0.0);
}

// SAME: 1 where any texel of its block differs (its first step: source's level 0 and second's, bit for bit; its
// others: any of source's texels 1), else 0
float same_block(ivec2 p)
{
    for (int y = 0; y < SAME_BLOCK; y++)
        for (int x = 0; x < SAME_BLOCK; x++)
        {
            ivec2 t = p * SAME_BLOCK + ivec2(x, y);
            if (pass.control.z == 0 ? any(notEqual(floatBitsToUint(texelFetch(source, t, 0)),
                floatBitsToUint(texelFetch(second, t, 0)))) : texelFetch(source, t, 0).x != 0.0)
                return 1.0;
        }
    return 0.0;
}

void main()
{
    ivec2 p = ivec2(gl_FragCoord.xy);
    int draw = pass.control.x;
    bool light = pass.control.y != 0;
    if (draw == SKY_DRAW_SAME)
    {
        result = vec4(same_block(p));
        return;
    }
    if (draw == SKY_DRAW_MAP_HR)
    {
        float hr_size = float(pass.control.z);
        vec4 sum = vec4(0.0);
        for (int y = 0; y < 2; y++)
            for (int x = 0; x < 2; x++)
                sum += face_colour_rgba(sky_direction((vec2(p) + (vec2(x, y) + 0.5) * 0.5) / hr_size));
        result = sum * 0.25;
        return;
    }
    // (MAP: level 0's radiance alone, into the map; the rest of it, its tables, kept)
    if (draw == SKY_DRAW_MAP && (p.x >= SKY_SIZE || p.y >= SKY_SIZE))
        discard;
    // (watching SAME's texel: level 0 as the map's, so the map as it is)
    if (pass.control.w != 0 && texelFetch(second, ivec2(0), 0).x == 0.0)
        discard;
    // (COPY, checking: the map as it is, HALO_LT_SKY_DUMP's)
    if (draw == SKY_DRAW_COPY)
    {
        result = texelFetch(source, p, 0);
        return;
    }
    // (below the map: HIGH's sums, TABLE's tables, from them; else zeros)
    if (p.y >= SKY_SIZE)
    {
        ivec2 at = p - ivec2(0, SKY_SIZE);
        result = !light ? vec4(0.0) :
            draw == SKY_DRAW_HIGH && at.x < SKY_SIZE ? leaf_sums(at) :
            draw == SKY_DRAW_TABLE && at.x < SKY_SIZE ? leaf_entry(at) :
            draw == SKY_DRAW_TABLE && at.x - SKY_SIZE < SKY_BLOCKS && at.y < SKY_BLOCKS ?
                block_entry(at - ivec2(SKY_SIZE, 0)) : vec4(0.0);
        return;
    }
    if (draw == SKY_DRAW_TABLE)
    {
        result = texelFetch(source, p, 0);
        return;
    }
    if (draw == SKY_DRAW_MAP)
    {
        vec3 sum = vec3(0.0);
        for (int y = 0; y < SUB; y++)
            for (int x = 0; x < SUB; x++)
                sum += face_colour(sky_direction((vec2(p) + (vec2(x, y) + 0.5) / float(SUB)) / float(SKY_SIZE)));
        vec3 radiance = sum / float(SUB * SUB);
        result = vec4(radiance, sky_luminance(radiance));
        return;
    }
    // (the harmonics' row: HIGH's, from level SH_LEVEL; LOW leaves it)
    if (p.y == SKY_SH_ROW && p.x >= SKY_SIZE && p.x < SKY_SIZE + 9)
    {
        if (draw != SKY_DRAW_HIGH || !light)
        {
            result = vec4(0.0);
            return;
        }
        int index = p.x - SKY_SIZE, side = SKY_SIZE >> SH_LEVEL;
        vec3 sum = vec3(0.0);
        for (int y = 0; y < side; y++)
            for (int x = 0; x < side; x++)
            {
                vec3 d = sky_direction((vec2(x, y) + 0.5) / float(side));
                sum += texelFetch(source, sky_level_texel(SH_LEVEL, ivec2(x, y)), 0).rgb * sky_sh_basis(index, d);
            }
        // (each texel's solid angle, the map being equal-area: 4 pi over the texels; the first's a: the sky a light,
        // lt/sky.glsl's sky_light_on)
        result = vec4(sum * (4.0 * SKY_PI / float(side * side)), index == 0 ? 1.0 : 0.0);
        return;
    }
    ivec2 at;
    int level = level_of(p, at);
    if (level < 0)
    {
        result = vec4(0.0);
        return;
    }
    if (level == 0 || (draw == SKY_DRAW_HIGH && level <= SH_LEVEL))
    {
        result = level == 0 && draw == SKY_DRAW_LOW ? radiance_texel(p) : texelFetch(source, p, 0);
        return;
    }
    if (draw == SKY_DRAW_LOW)
    {
        result = level <= SH_LEVEL ? level_mean(0, at << level, 1 << level) : vec4(0.0);
        return;
    }
    // (HIGH: the levels past SH_LEVEL from it; the top none where the sky is no light)
    result = level == SKY_LEVELS && !light ? vec4(0.0) :
        level_mean(SH_LEVEL, at << (level - SH_LEVEL), 1 << (level - SH_LEVEL));
}
