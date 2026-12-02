// The light tree (~/dev/rt2-material-pass.md section 5, M5), now a flat power table: the level's emissive
// triangles, a leaf each, each with its power, in the hit set's storage buffer at binding 3 (xgpu_vulkan_rt.c's
// xgpu_vulkan_rt_light_tree), made by the indirect kernel's TREE draws (xgpu_vulkan_lt_indirect.c's
// indirect_light_tree), a texel an item:
//
// - TREE_HEAD (once a set of emitters): the header, and each leaf's mark where its emitter is dark (tree_dark); leaf
//   i is the list's emitter i;
// - TREE_EMIT (every frame, first): each leaf's triangle evaluated once (its area, normal and emission), into the
//   scratch nodes past the leaves (tree_emit), which the materials and the leaves read;
// - TREE_MATERIALS (every frame, before the leaves): each emitting shader's normalization (its list's triangles of
//   one material together, xgpu_vulkan_rt_emitters' ranges): sum A lum(I) over sum A lum(E) of its triangles that
//   have an intensity, kept in the tree's material table (TREE_MATERIAL_TABLE + material);
// - TREE_LEAVES (every frame): each leaf's triangle's power from its material's emission (lt/material.glsl's
//   evaluation at the triangle's middle, over the triangle's own footprint: the map's level whose texel covers it, so
//   its mean), pi x area x the emission's luminance (one-sided: a Lambertian emitter's exitance), and the leaf's
//   record, everything a sample of it reads in one place (tree_leaf_corners);
// - TREE_SCAN, TREE_SPLIT and TREE_ALIAS (every frame some leaf was made again, after the leaves): the leaves' alias
//   table (tree_pick's), kept as it is in the frames none was (with the leaves' records it was made from);
// - TREE_KEEP (every frame, last): each material's animated values as its leaves now have them (tree_keep), which the
//   next frame's TREE_EMIT, TREE_MATERIALS and TREE_LEAVES compare (tree_still): a structure leaf whose material's
//   animated values are the same keeps what it holds, the same evaluation of the same inputs (the draw's TREE_ALL bit
//   makes every leaf again: a new list, buffer, kernels or textures, xgpu_vulkan_lt_indirect.c's indirect_light_tree).
// The samples draw a leaf from the alias table in O(1) (tree_pick): one bucket, one comparison, no search; no
// hierarchy is walked, so none is built (no Morton codes, sort or refit: a new set of emitters costs one draw, not a
// sort of the whole list).
// The emitters' list (xgpu_vulkan_rt.c's xgpu_vulkan_rt_emitters, in the hit table at the list's word): 8 words (the
// count, the box's low corner and its size), then TREE_EMITTER_WORDS an emitter (its corners, its mesh, its triangle,
// its material, its instance's owner, its slot, whether it is an object's additive part's glow (tree_glow), whether
// its material has an object's entries in the list (tree_still); its shader's intensity is its material record's,
// tree_given). The structure's emitters (owner 0, slot TREE_NONE) have their corners in the world; a rigid object's
// (each triangle of its node's mesh whose model material glows on it: its self-illumination colour not black) in its
// mesh's space (a skinned one's rest corners, its corners this frame the skinning's output), placed each frame by its
// slot's instance (tree_entry_corner), its radiance its material's emission
// as drawn (tree_entry_material).
//
// An emitter's radiance (the one unit, as every light's): its material's evaluated emission there, the
// self-illumination map's pattern and colour, normalized over the shader's surface (the area-weighted mean of its
// triangles' emission), by its shader's intensity: L(x) = E(x) x lum(I) / lum(mean E), so the shader's surface
// sends exactly the light its intensity gives it (sum A lum(L) = sum A lum(I)), the pattern deciding where. A self-illumination map is display-referred
// (capped at white: a lamp's pattern and colour, not its intensity); the shader's radiosity power and colour of
// emitted light are the designer's physical intensity for it, what the lightmap was baked with (an emissive texture
// times an emissive intensity, as physically based engines author emitters). The intensity is the shader's material
// record's (tree_given: the radiosity power by the colour of emitted light); a shader with no radiosity power
// lights nothing (its intensity 0). The tree's words: TREE_HEADER (the count N, 0, 0, the padded count P, the
// list's word), the alias table's P buckets of 4 words (tree_pick's: its threshold, its alias, its own leaf's units,
// 0), then N leaves of 16 words (the leaf's record: 0-2, 4-6 and 8-10 its corners as its list entry keeps them (the
// structure's in the world, an object's in its mesh's space), 3 the power, 7, 11 and 14 its radiance (its material's
// emission over its own footprint by its shader's intensity, which the samples read: tree_light), 12 its emitter
// (the list's, its own index), 13 1 where it is dark (tree_dark), else 2 where its lit side faces against its
// corners' winding (tree_leaf_normal), 15 its slot (TREE_NONE the structure's)), N scratch nodes (TREE_EMIT's), the
// material table, N words no longer used, then the power table's sums (tree_sums_base), the split's
// (tree_split_base) and each material's kept animated values (tree_kept_slot, TREE_KEEP's).
//
// Sampling (tree_pick, lt/di.glsl's level light sources' candidates): a leaf by its power (the alias table), a point
// of its triangle by the solid angle it fills (tree_leaf_draw); its light (tree_light) its material's emission there,
// evaluated at the shadow ray's footprint. A leaf is the candidate set's row DI_TREE_ROW + its emitter (the same
// until the list is made again). The pass's draws read the table its last draw made (the indirect kernel's, after
// the direct light's): a buffer not yet made is the hit table's stand-in, whose word 0 (mesh 0's record, never a
// mesh) says no emitter.

// (coherent only in the kernel that makes it (a coherent buffer's loads are made where every invocation sees each
// other's stores: past the multiprocessor's own cache, at the device's); the kernels that only sample it read it
// readonly, cached where they run)
#if defined(LT_INDIRECT) && !(defined(LT_PART_GRID) || defined(LT_PART_BOUNCE) || defined(LT_PART_SPECULAR) || \
    defined(LT_PART_CACHE))
#define TREE_BUILDS
layout(set = 4, binding = 3, std430) coherent buffer LightTree
#else
layout(set = 4, binding = 3, std430) readonly buffer LightTree
#endif
{
    uint words[];
} ltree;

// the skinning's output (xgpu_vulkan_rt.c's rt_skin: each skinned object's positions, three floats a vertex, in its
// instance's space, at its slot's word 13), else the hit table: a skinned object's emitters' corners this frame
layout(set = 4, binding = 5, std430) readonly buffer SkinOut
{
    uint words[];
} skin_out;

#define TREE_HEAD 0
#define TREE_LEAVES 3
#define TREE_MATERIALS 5
#define TREE_RAYS 6
#define TREE_SCAN 7
#define TREE_SPLIT 8
#define TREE_EMIT 9
#define TREE_KEEP 10
#define TREE_ALIAS 11
// (with a draw's mode: every leaf made again, none kept: tree_still)
#define TREE_ALL 256u
#define TREE_HEADER 64u
#define TREE_NONE 0xFFFFFFFFu
#define TREE_NODE_WORDS 16u
#define TREE_PI 3.14159265
#define TREE_EMITTER_WORDS 16u
// (the candidate rows of the tree's leaves: above every light table row; a reservoir keeps its row x 32 exactly in a
// float below 2^24, so up to 2^19 - DI_TREE_ROW leaves)
#define DI_TREE_ROW 65536

// whether a candidate row is the frame's dynamic lights' (its stable id in texel 7), not the level's or the tree's
bool di_dynamic_row(int row)
{
    return row >= DI_DYNAMIC_ROW && row < DI_TREE_ROW;
}

// ---------- a receiver's footprint (lt/di.glsl's di_footprint, the triangles' light, the flashlight's)

// the mean over a footprint S of cos / d^2 toward a point q: S the square of side wide in the plane of n about p (a
// pixel's footprint, a ray's hit's: its cone's width), Omega_S / |S| with Omega_S the solid angle S subtends at q
// (dOmega = cos dA / d^2; Van Oosterom and Strackee, 1983, on S's two triangles): exact, bounded (Omega_S <= 2 pi), the
// point's cos / d^2 far off. -1 where it does not apply (no footprint, q behind the plane)
float footprint_geometry(vec3 p, vec3 n, vec3 q, float wide)
{
    if (!(wide > 0.0) || !(dot(n, q - p) > 0.0))
        return -1.0;
    vec3 a = normalize(abs(n.z) < 0.9 ? cross(n, vec3(0.0, 0.0, 1.0)) : cross(n, vec3(1.0, 0.0, 0.0)));
    vec3 b = cross(n, a);
    float half_side = 0.5 * wide;
    vec3 r[4];
    r[0] = p + (-a - b) * half_side - q;
    r[1] = p + (a - b) * half_side - q;
    r[2] = p + (a + b) * half_side - q;
    r[3] = p + (-a + b) * half_side - q;
    float omega = 0.0;
    for (int k = 0; k < 2; k++)
    {
        vec3 u = r[0], v = r[1 + k], w = r[2 + k];
        float lu = length(u), lv = length(v), lw = length(w);
        float triple = abs(dot(u, cross(v, w)));
        float below = lu * lv * lw + dot(u, v) * lw + dot(u, w) * lv + dot(v, w) * lu;
        omega += 2.0 * atan(triple, below);
    }
    return omega / (wide * wide);
}

// an area light's point q's geometry at a receiver p (n its geometric normal, l toward q, d2 the distance squared):
// cos / d^2 over the receiver's footprint wide (footprint_geometry), the point's where none applies
float area_geometry(vec3 p, vec3 n, vec3 q, vec3 l, float d2, float wide)
{
    float g = footprint_geometry(p, n, q, wide);
    return g >= 0.0 ? g : dot(n, l) / d2;
}

// ---------- a triangle's point drawn by its solid angle (lt/di.glsl's triangles, the tree's leaves)

// a triangle's (its corner c0, its edges e1, e2, its area) candidate point for p drawn by the solid angle it fills seen from p (Arvo 1995's spherical triangle
// sampling) where it fills one the sampler draws in floats as it says it does (DI_SOLID_ANGLE_MIN to _MAX sr): xi, given as two numbers in [0, 1), made the point's own
// (the same xi di_light reads, uniform over the triangle's area), and its density over xi returned (1: drawn by
// area, xi as given). Drawn by area, a point of a lamp right beside the receiver (a Covenant shield's base, an
// Elite's armour lamps at its feet) has light about 1 / d^2, a candidate weight thousands of times the others' and
// drawn rarely: its pixel and the neighbours that reuse it flash for as long as the reservoirs keep it, and the
// denoiser, whose history the moving lamp's own light keeps short, never averages it away. By solid angle each
// candidate's weight is at most the light's radiance times the solid angle: bounded however near. The sample a
// reservoir keeps is still the light's point (xi as area coordinates), so the reuse's shifts are unchanged.
// Near a whole hemisphere (a receiver within a hair of the emitter's plane over it: a bounce's hit where a fixture's
// lip meets its lamp) the sampler in floats no longer draws by the solid angle: its points' true density there was
// up to 10^5 times the one returned (E[1 / density] over its draws, 1 where they agree: 1076 at 10 um over a 1 m
// lamp), each such candidate a weight that many times too large, the single bright dots on a10's deck. Above
// DI_SOLID_ANGLE_MAX, pbrt-v4's limit for its spherical triangle sampler (MaxSphericalSampleArea, Pharr, Jakob and
// Humphreys 2023, section 6.5.4), the triangle is drawn by area: the density returned is the density drawn
#define DI_SOLID_ANGLE_MIN 1.0e-3
#define DI_SOLID_ANGLE_MAX 6.22
float triangle_draw(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, inout vec2 xi)
{
    vec3 a = c0 - p, b = a + e1, c = a + e2;
    float la = length(a), lb = length(b), lc = length(c);
    if (la < 1.0e-5 || lb < 1.0e-5 || lc < 1.0e-5)
        return 1.0;
    a /= la;
    b /= lb;
    c /= lc;
    // (the solid angle, Van Oosterom and Strackee's)
    float triple = dot(a, cross(b, c));
    float omega = 2.0 * atan(abs(triple), 1.0 + dot(a, b) + dot(b, c) + dot(c, a));
    if (!(omega >= DI_SOLID_ANGLE_MIN && omega <= DI_SOLID_ANGLE_MAX))
        return 1.0;
    // (the spherical triangle's angles at a and b; c's from the area)
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12)
        return 1.0;
    n_ab = normalize(n_ab);
    n_ac = normalize(n_ac);
    n_bc = normalize(n_bc);
    float alpha = acos(clamp(dot(n_ab, n_ac), -1.0, 1.0));
    float cos_c = dot(a, b), sin_alpha = sin(alpha);
    // (Arvo: the sub-triangle of area xi.x x omega, its third corner c2 on the arc a-c, then a point on the arc b-c2)
    float part = xi.x * omega;
    float s = sin(part - alpha), t = cos(part - alpha);
    float u = t - cos(alpha), v = s + sin_alpha * cos_c;
    float q = clamp(((v * t - u * s) * cos(alpha) - v) / max((v * s + u * t) * sin_alpha, 1.0e-12), -1.0, 1.0);
    vec3 c_ortho = c - dot(c, a) * a;
    if (dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    vec3 c2 = q * a + sqrt(max(1.0 - q * q, 0.0)) * normalize(c_ortho);
    float z = 1.0 - xi.y * (1.0 - dot(c2, b));
    vec3 c2_ortho = c2 - dot(c2, b) * b;
    if (dot(c2_ortho, c2_ortho) < 1.0e-12)
        return 1.0;
    vec3 d = z * b + sqrt(max(1.0 - z * z, 0.0)) * normalize(c2_ortho);
    // (the direction onto the triangle's plane: its point, as area coordinates)
    vec3 normal = cross(e1, e2);
    float along = dot(d, normal);
    if (abs(along) < 1.0e-12)
        return 1.0;
    float hit = dot(c0 - p, normal) / along;
    if (!(hit > 0.0))
        return 1.0;
    vec3 rel = p + d * hit - c0;
    float area2 = dot(normal, normal);
    float b1 = clamp(dot(cross(rel, e2), normal) / area2, 0.0, 1.0);
    float b2 = clamp(dot(cross(e1, rel), normal) / area2, 0.0, 1.0);
    float sum = b1 + b2;
    if (sum > 1.0)
    {
        b1 /= sum;
        b2 /= sum;
        sum = 1.0;
    }
    xi = vec2(sum * sum, sum > 0.0 ? b2 / sum : 0.0);
    // (the density over xi: the solid angle's 1 / omega as one over area (cos at the light / d^2), by the area,
    // the area-coordinates' Jacobian: the triangle's area over xi's unit square)
    vec3 point = c0 + e1 * b1 + e2 * b2, to = point - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}


// the density over xi (in triangle_draw's measure) of the triangle's point at xi drawn for p by triangle_draw: by
// the solid angle where it fills DI_SOLID_ANGLE_MIN to _MAX seen from p, else 1 (by area), as triangle_draw draws it
float triangle_density(vec3 c0, vec3 e1, vec3 e2, float area, vec3 p, vec2 xi)
{
    vec3 a = c0 - p, b = a + e1, c = a + e2;
    float la = length(a), lb = length(b), lc = length(c);
    if (la < 1.0e-5 || lb < 1.0e-5 || lc < 1.0e-5)
        return 1.0;
    a /= la;
    b /= lb;
    c /= lc;
    float omega = 2.0 * atan(abs(dot(a, cross(b, c))), 1.0 + dot(a, b) + dot(b, c) + dot(c, a));
    if (!(omega >= DI_SOLID_ANGLE_MIN && omega <= DI_SOLID_ANGLE_MAX))
        return 1.0;
    vec3 n_ab = cross(a, b), n_ac = cross(a, c), n_bc = cross(b, c);
    vec3 c_ortho = c - dot(c, a) * a;
    vec3 normal = cross(e1, e2);
    // (triangle_draw's fallbacks to the area's draw, where its spherical triangle is degenerate)
    if (dot(n_ab, n_ab) < 1.0e-12 || dot(n_ac, n_ac) < 1.0e-12 || dot(n_bc, n_bc) < 1.0e-12 ||
        dot(c_ortho, c_ortho) < 1.0e-12)
        return 1.0;
    float s = sqrt(xi.x);
    vec3 to = c0 + e1 * (s * (1.0 - xi.y)) + e2 * (s * xi.y) - p;
    float d2 = max(dot(to, to), 1.0e-12);
    float cos_light = abs(dot(normalize(normal), to)) * inversesqrt(d2);
    return area * cos_light / (omega * d2);
}

// ---------- the tree as the pass reads it (its header's)

uint tree_built_count()
{
    return ltree.words[0];
}

uint tree_at(uint node)
{
    return TREE_HEADER + 4u * ltree.words[3] + node * TREE_NODE_WORDS;
}

float tree_word_float(uint at)
{
    return uintBitsToFloat(ltree.words[at]);
}

vec3 tree_word_vec3(uint at)
{
    return vec3(tree_word_float(at), tree_word_float(at + 1u), tree_word_float(at + 2u));
}


// (xgpu_stream.h's XGPU_WORLD_RT_MATERIALS: the tree's material table's length)
#define TREE_MATERIAL_TABLE 4096u

// ---------- the leaves' alias table (TREE_SCAN, TREE_SPLIT and TREE_ALIAS, every frame after the leaves): a leaf
// in O(1)
//
// A candidate's leaf is drawn by its power alone, from an alias table (Walker 1977): P buckets of equal chance,
// bucket j keeping its own leaf below its threshold, else its alias, so a draw is one bucket's read and one
// comparison, and the leaf's chance one more word: no search of the powers' sums (the guide table's bucket, then
// steps between its leaves and two checks, each read waiting on the one before: lt/di.glsl's light choice was a
// quarter of the lighting's time) and no walk of a tree's levels. The view's spatial importance a tree's walk gave
// is the reservoirs' reuse's (lt/di.glsl's temporal and spatial merges).
//
// The table is in whole units, so that what it draws is exactly what it says: each leaf's weight m (tree_units,
// TREE_SPLIT's first step: its power's share of 2^31 in whole units, at least 1 where it has power, so no leaf with
// light is ever left out), each bucket 2^31 / P units (P a power of 2: a 32-bit number's top log2 P bits are its
// bucket exactly, the rest its comparison's), the leaves whose m fills no bucket (m at most a bucket: "small") and
// the rest ("large") paired as the sweep of Hubschle-Schneider and Sanders pairs them ("Parallel Weighted Random
// Sampling", 2019: small leaf a's bucket's rest goes to the large leaf whose surplus reaches past a's deficits
// before it; a large leaf's bucket keeps what is left of it once the small leaves before its surplus's end have
// taken theirs, its rest the next large leaf's), each bucket made on its own from searches of the small leaves'
// deficits' and the large leaves' surpluses' prefix sums (their parallel split's; TREE_SPLIT's scan: Hillis and
// Steele's, on integers, so exact). In whole units the sweep's books balance exactly: each leaf's buckets hold m of
// its units, no more, no less (tree_alias proves it), so a leaf's chance is m / 2^31 exactly, which the RIS divides
// by (lt/di.glsl's di_ris): unbiased whatever the floats of the powers. The units the m leave over (the margin
// tree_units keeps: about P / 2 units, P / 2^32 of the whole) are no leaf's: a draw of them finds none (the
// candidate empty, as a leaf of no light's).
// The words: after the leaves' map, 16-byte aligned, the sums' two halves (P floats each; the last step's half the
// sums; TREE_SCAN's: Hillis and Steele's scan, each step i's sum with i - 2^s's) and the split's two halves (P pairs
// of words each: the deficits' and surpluses' sums up to and with each leaf)
uint tree_sums_base(uint padded, uint count)
{
    return (TREE_HEADER + 4u * padded + 2u * count * TREE_NODE_WORDS + TREE_MATERIAL_TABLE + count + 3u) & ~3u;
}

// the split's half h (TREE_SPLIT's step s writes half s & 1)
uint tree_split_base(uint padded, uint count, uint h)
{
    return tree_sums_base(padded, count) + 2u * padded + h * 2u * padded;
}

// a bucket's words: its threshold (its own leaf where the comparison's number is below it), its alias (TREE_NONE
// none: the units no leaf holds), its own leaf's units m (TREE_SPLIT's, its chance m / 2^31)
uint tree_bucket(uint j)
{
    return TREE_HEADER + 4u * j;
}

// a material's 8 words of animated values its leaves were made from (TREE_KEEP's), after the power table's sums and
// the split's (6 P words)
uint tree_kept_slot(uint padded, uint count, uint material)
{
    return tree_sums_base(padded, count) + 6u * padded + material * 8u;
}

// the half the scan's last step wrote (its log2 P steps, step s into half s & 1)
uint tree_sums_half(uint padded)
{
    return uint(findMSB(padded) - 1) & 1u;
}

// the leaves' total power (0 no tree): the power table's
float tree_power()
{
    uint n = tree_built_count();
    if (n == 0u)
        return 0.0;
    uint padded = ltree.words[3];
    return tree_word_float(tree_sums_base(padded, table.words[ltree.words[4]]) + tree_sums_half(padded) * padded + n -
        1u);
}

// a leaf drawn by the 32 uniform bits r: its place in the tree (-1 none), its chance (its units' share of 2^31,
// exactly what the table draws). r's top log2 P bits are the bucket, uniform over the P buckets; its other 32 -
// log2 P bits, less their lowest, a number uniform over the bucket's 2^(31 - log2 P) units, kept below its threshold
int tree_pick(uint r, out float chance)
{
    chance = 0.0;
    uint n = tree_built_count();
    if (n == 0u)
        return -1;
    uint s = uint(findMSB(ltree.words[3]));
    uint j = s == 0u ? 0u : r >> (32u - s), at = tree_bucket(j);
    uint i = ((r << s) >> (s + 1u)) < ltree.words[at] ? j : ltree.words[at + 1u];
    // (TREE_NONE: the units no leaf holds; a leaf past the list's never holds any)
    if (i >= n)
        return -1;
    chance = float(i == j ? ltree.words[at + 2u] : ltree.words[tree_bucket(i) + 2u]) * (1.0 / 2147483648.0);
    return chance > 0.0 ? int(i) : -1;
}

// ---------- an emitter's entry in the list (the structure's corners in the world; a model's in its mesh's space,
// placed by its slot's instance this frame: pass.owners.w, xgpu_vulkan_rt.c's xgpu_vulkan_rt_emitter_slots_at, 16
// words a slot, its transform (row-major 3x4), its built instance's id at word 12 and a skinned one's positions' word in
// the skinning's output at word 13; a skinned model's corners those positions this frame, its list's its rest ones)

// an entry's slot (TREE_NONE: the structure's)
uint tree_entry_slot(uint entry)
{
    return table.words[entry + 13u];
}

// a model entry's built instance this frame (TREE_NONE: not in the scene, no light)
uint tree_entry_instance(uint entry)
{
    uint slot = tree_entry_slot(entry);
    return slot == TREE_NONE || pass.owners.w == 0u ? TREE_NONE : table.words[pass.owners.w + slot * 16u + 12u];
}

// a skinned model entry's positions' word in the skinning's output this frame (TREE_NONE: a rigid one's, or the
// structure's)
uint tree_entry_skin(uint entry)
{
    uint slot = tree_entry_slot(entry);
    return slot == TREE_NONE || pass.owners.w == 0u ? TREE_NONE : table.words[pass.owners.w + slot * 16u + 13u];
}

// whether an entry's emitter is in the scene this frame
bool tree_entry_here(uint entry)
{
    return tree_entry_slot(entry) == TREE_NONE || tree_entry_instance(entry) != TREE_NONE;
}

// a point (w 1) or direction (w 0) of a mesh in the world by its slot's transform (at: the slot's word)
vec3 tree_slot_world(uint at, vec3 v, float w)
{
    vec4 x = vec4(v, w);
    return vec3(dot(uintBitsToFloat(uvec4(table.words[at], table.words[at + 1u], table.words[at + 2u],
        table.words[at + 3u])), x), dot(uintBitsToFloat(uvec4(table.words[at + 4u], table.words[at + 5u],
        table.words[at + 6u], table.words[at + 7u])), x), dot(uintBitsToFloat(uvec4(table.words[at + 8u],
        table.words[at + 9u], table.words[at + 10u], table.words[at + 11u])), x));
}

// a point (w 1) or direction (w 0) of an entry's mesh in the world
vec3 tree_entry_world(uint entry, vec3 v, float w)
{
    uint slot = tree_entry_slot(entry);
    if (slot == TREE_NONE || pass.owners.w == 0u)
        return v;
    return tree_slot_world(pass.owners.w + slot * 16u, v, w);
}

// an entry's corner k in the world this frame: a skinned one's as skinned (its vertex's in the skinning's output),
// else its list's (a model's in its mesh's space)
vec3 tree_entry_corner(uint entry, int k)
{
    uint at = entry + uint(k) * 3u, skin = tree_entry_skin(entry);
    if (skin != TREE_NONE)
    {
        uint mesh = table.words[entry + 9u], primitive = table.words[entry + 10u];
        at = skin + table.words[table.words[mesh << 2] + primitive * 3u + uint(k)] * 3u;
        return tree_entry_world(entry, vec3(uintBitsToFloat(skin_out.words[at]),
            uintBitsToFloat(skin_out.words[at + 1u]), uintBitsToFloat(skin_out.words[at + 2u])), 1.0);
    }
    return tree_entry_world(entry, vec3(uintBitsToFloat(table.words[at]), uintBitsToFloat(table.words[at + 1u]),
        uintBitsToFloat(table.words[at + 2u])), 1.0);
}

// ---------- an object's additive part's glow (a GLOW instance's entry: entry word 14 set; xgpu_stream.h's struct
// xgpu_world_rt_glow, its slot's words 14 and 15 its glows' first word and count, xgpu_vulkan_rt.c's
// xgpu_vulkan_rt_emitter_slots_at)
//
// The glow's emission is its shader's draw run as the pixel shader runs it (port/linux/src/xgpu_spirv.c's combiners,
// nv2a_psh.c's decoding, operation for operation): its maps sampled at the mesh's coordinates through their draw's
// transforms, its stages' combiners on the registers with the stages' constants as its object's draw sets them now,
// then the final combiner. The draw's last stage multiplies by its fade (its fade source's value), the glow seen face
// on: its vertex colours white. It is display-referred, as a model's glow is: its radiance what it shows, by 1
// (tree_material), linear (^2.2)

// a combiner input byte's value (rgb, or the alpha portion's: its blue, or its alpha) with its mapping
vec3 glow_mapped(vec3 v, uint mapping)
{
    if (mapping == 0u)
        return max(v, 0.0);
    if (mapping == 1u)
        return 1.0 - clamp(v, 0.0, 1.0);
    if (mapping == 2u)
        return 2.0 * max(v, 0.0) - 1.0;
    if (mapping == 3u)
        return 1.0 - 2.0 * max(v, 0.0);
    if (mapping == 4u)
        return max(v, 0.0) - 0.5;
    if (mapping == 5u)
        return 0.5 - max(v, 0.0);
    return mapping == 6u ? v : -v;
}

vec3 glow_input(vec4 r[14], uint byte, bool alpha_portion)
{
    vec4 source = r[min(byte & 15u, 13u)];
    vec3 v = alpha_portion ? vec3((byte & 16u) != 0u ? source.a : source.b) :
        ((byte & 16u) != 0u ? vec3(source.a) : source.rgb);
    return glow_mapped(v, (byte >> 5) & 7u);
}

// an output's mapping (its flags' 0x38)
vec3 glow_output(vec3 v, uint flags)
{
    uint mapping = flags & 0x38u;
    if (mapping == 0x08u)
        v -= 0.5;
    else if (mapping == 0x10u)
        v *= 2.0;
    else if (mapping == 0x18u)
        v = 2.0 * (v - 0.5);
    else if (mapping == 0x20u)
        v *= 4.0;
    else if (mapping == 0x30u)
        v *= 0.5;
    return clamp(v, -1.0, 1.0);
}

// a register a combiner writes (v0, v1, t0-t3, r0, r1; else none)
bool glow_destination(uint reg)
{
    return reg == 4u || reg == 5u || (reg >= 8u && reg <= 13u);
}

// a final combiner input byte's value (its register, the v1 + r0 sum and E x F among them; unsigned identity or invert)
vec3 glow_final_input(vec4 r[14], vec3 sum, vec3 product, uint byte, bool alpha_portion)
{
    uint reg = byte & 15u;
    vec4 source = reg == 14u ? vec4(sum, 0.0) : reg == 15u ? vec4(product, 0.0) : (reg == 1u || reg == 2u) ? vec4(0.0) :
        r[min(reg, 13u)];
    vec3 v = alpha_portion ? vec3((byte & 16u) != 0u ? source.a : source.b) :
        ((byte & 16u) != 0u ? vec3(source.a) : source.rgb);
    return (byte & 32u) != 0u ? 1.0 - clamp(v, 0.0, 1.0) : clamp(v, 0.0, 1.0);
}

// a glow's map k at the mesh's coordinates st (their derivatives dx, dy), through its transform, wrapped or clamped to
// its edge as its draw addresses it, point sampled where its draw is unfiltered
vec4 glow_map(uint at, uint k, vec2 st, vec2 dx, vec2 dy)
{
    uint slot = table.words[at + 56u + k], flags = table.words[at + 6u];
    if (slot == 0u || k >= table.words[at + 5u])
        return vec4(0.0);
    uint row = at + 60u + k * 8u;
    vec4 u = uintBitsToFloat(uvec4(table.words[row], table.words[row + 1u], table.words[row + 2u], table.words[row + 3u]));
    vec4 v = uintBitsToFloat(uvec4(table.words[row + 4u], table.words[row + 5u], table.words[row + 6u],
        table.words[row + 7u]));
    vec2 c = vec2(dot(u, vec4(st, 0.0, 1.0)), dot(v, vec4(st, 0.0, 1.0)));
    vec2 cx = vec2(dot(u.xy, dx), dot(v.xy, dx)), cy = vec2(dot(u.xy, dy), dot(v.xy, dy));
    vec2 edge = 0.5 / vec2(textureSize(hit_textures[nonuniformEXT(min(slot, HIT_TEXTURES - 1u))], 0));
    if ((flags & (16u << k)) != 0u)
        c.x = clamp(c.x, edge.x, 1.0 - edge.x);
    if ((flags & (256u << k)) != 0u)
        c.y = clamp(c.y, edge.y, 1.0 - edge.y);
    return eval_texel(slot, c, cx, cy, (flags & (1u << k)) != 0u);
}

// the glow at word at, at the mesh's coordinates st over the footprint dx, dy: what its draw adds (0 to 1, display)
vec3 glow_run(uint at, vec2 st, vec2 dx, vec2 dy)
{
    // (the registers: zero, c0, c1, fog, v0, v1, two unused, t0-t3, r0, r1)
    vec4 r[14];
    for (int k = 0; k < 14; k++)
        r[k] = vec4(0.0);
    r[4] = vec4(1.0);
    r[5] = vec4(1.0);
    for (uint k = 0u; k < 4u; k++)
        r[8u + k] = glow_map(at, k, st, dx, dy);
    // (r0's alpha starts as t0's)
    r[12].a = r[8].a;
    uint combiners = table.words[at + 2u], stages = min(combiners & 255u, 8u);
    for (uint stage = 0u; stage < stages; stage++)
    {
        r[1] = eval_color(table.words[at + 40u + ((combiners & 0x1000u) != 0u ? stage : 0u)]);
        r[2] = eval_color(table.words[at + 48u + ((combiners & 0x10000u) != 0u ? stage : 0u)]);
        vec3 ab[2], cd[2], sum[2];
        uint outputs[2];
        for (uint portion = 0u; portion < 2u; portion++)
        {
            bool alpha = portion == 1u;
            uint inputs = table.words[at + (alpha ? 24u : 8u) + stage];
            outputs[portion] = table.words[at + (alpha ? 32u : 16u) + stage];
            uint flags = outputs[portion] >> 12;
            vec3 a = glow_input(r, (inputs >> 24) & 255u, alpha), b = glow_input(r, (inputs >> 16) & 255u, alpha);
            vec3 c = glow_input(r, (inputs >> 8) & 255u, alpha), d = glow_input(r, inputs & 255u, alpha);
            ab[portion] = !alpha && (flags & 2u) != 0u ? vec3(dot(a, b)) : a * b;
            cd[portion] = !alpha && (flags & 1u) != 0u ? vec3(dot(c, d)) : c * d;
            if ((flags & 4u) != 0u)
            {
                bool high = (combiners & 0x100u) != 0u ? r[12].a >= 0.5 :
                    (int(r[12].a * 255.0 + 0.5) & 1) != 0;
                sum[portion] = high ? cd[portion] : ab[portion];
            }
            else
                sum[portion] = ab[portion] + cd[portion];
            ab[portion] = glow_output(ab[portion], flags);
            cd[portion] = glow_output(cd[portion], flags);
            sum[portion] = glow_output(sum[portion], flags);
        }
        // (written back once both portions have read their inputs)
        for (uint portion = 0u; portion < 2u; portion++)
        {
            bool alpha = portion == 1u;
            uint o = outputs[portion], flags = o >> 12;
            uint to_ab = (o >> 4) & 15u, to_cd = o & 15u, to_sum = (o >> 8) & 15u;
            if (glow_destination(to_ab))
            {
                if (alpha)
                    r[to_ab].a = ab[1].x;
                else
                {
                    r[to_ab].rgb = ab[0];
                    if ((flags & 0x80u) != 0u)
                        r[to_ab].a = ab[0].b;
                }
            }
            if (glow_destination(to_cd))
            {
                if (alpha)
                    r[to_cd].a = cd[1].x;
                else
                {
                    r[to_cd].rgb = cd[0];
                    if ((flags & 0x40u) != 0u)
                        r[to_cd].a = cd[0].b;
                }
            }
            if (glow_destination(to_sum))
            {
                if (alpha)
                    r[to_sum].a = sum[1].x;
                else
                    r[to_sum].rgb = sum[0];
            }
        }
    }
    // (the draw's last stage: r0 by its fade)
    r[12].rgb = clamp(r[12].rgb * uintBitsToFloat(table.words[at + 7u]), -1.0, 1.0);
    uint abcd = table.words[at + 3u], efg = table.words[at + 4u];
    if (abcd == 0u && efg == 0u)
        return clamp(r[12].rgb, 0.0, 1.0);
    vec3 product = glow_final_input(r, vec3(0.0), vec3(0.0), (efg >> 24) & 255u, false) *
        glow_final_input(r, vec3(0.0), vec3(0.0), (efg >> 16) & 255u, false);
    vec3 v1 = clamp(r[5].rgb, 0.0, 1.0), r0 = clamp(r[12].rgb, 0.0, 1.0);
    vec3 sum = ((efg & 0x40u) != 0u ? 1.0 - v1 : v1) + ((efg & 0x20u) != 0u ? 1.0 - r0 : r0);
    if ((efg & 0x80u) != 0u)
        sum = clamp(sum, 0.0, 1.0);
    vec3 fa = glow_final_input(r, sum, product, (abcd >> 24) & 255u, false);
    vec3 fb = glow_final_input(r, sum, product, (abcd >> 16) & 255u, false);
    vec3 fc = glow_final_input(r, sum, product, (abcd >> 8) & 255u, false);
    vec3 fd = glow_final_input(r, sum, product, abcd & 255u, false);
    return clamp(fa * fb + (1.0 - fa) * fc + fd, 0.0, 1.0);
}

// a glow entry's material at st over dx, dy: its emission its glow's (unknown where its instance has none this frame)
Material tree_glow(uint entry, vec2 st, vec2 dx, vec2 dy, mat3 tbn)
{
    Material m;
    m.known = false;
    uint slot = tree_entry_slot(entry);
    if (slot == TREE_NONE || pass.owners.w == 0u)
        return m;
    uint at = pass.owners.w + slot * 16u, first = table.words[at + 14u], count = table.words[at + 15u];
    uint material = table.words[entry + 11u];
    for (uint k = 0u; k < count && k < 64u; k++)
    {
        uint glow = first + k * 96u;
        if (table.words[glow + 1u] != material)
            continue;
        m.known = true;
        m.diffuse = vec3(0.0);
        m.specular = vec3(0.0);
        m.emission = pow(glow_run(glow, st, dx, dy), vec3(2.2));
        m.texture_result = vec3(0.0);
        m.mask = 0.0;
        m.illumination = vec3(0.0);
        m.normal = normalize(tbn[2]);
        m.roughness = 1.0;
        return m;
    }
    return m;
}

// whether an entry is an object's additive part's glow (tree_glow)
bool tree_entry_glow(uint entry)
{
    return table.words[entry + 14u] != 0u;
}

// an entry's material at base coordinates st (the mesh's) over the footprint dx, dy: an environment shader's (the
// structure's), or a model's with its object's colours this frame (lt/material.glsl's instance_colours at
// pass.owners.z, the scene's copy; material_model). Never a glow's (tree_entry_glow): its draw is run by the leaves
// alone (tree_emitter_emission's tree_glow). Evaluated by the leaves alone, once a leaf a frame: the samples read the
// leaf's kept radiance (tree_light). A model's glow has no
// radiosity power: its radiance is what it shows, its emission as drawn (the content is display-referred and the
// pass's unit 1 is display white, so what the camera sees of the glow is its radiance: its intensity 1,
// tree_material's)
Material tree_entry_material(uint entry, vec2 st, vec2 dx, vec2 dy, mat3 tbn, vec3 view_axis)
{
    uint material = table.words[entry + 11u];
    if (tree_entry_slot(entry) == TREE_NONE)
        return material_environment(material, st, dx, dy, tbn, view_axis, pass.owners.y);
    vec3 si, cc;
    instance_colours(pass.owners.z, tree_entry_instance(entry), material, si, cc);
    return material_model(material, st, dx, dy, tbn, view_axis, si, cc);
}

// ---------- a leaf's record (TREE_LEAVES' 16 words: what a candidate of it reads, in one place, one leaf's read)

// a leaf's corners now (at: its record's word), false where its object is not in the scene this frame (no light):
// the structure's as kept (in the world, as the list's entry has them); a rigid object's kept ones (its mesh's) by
// its slot's transform this frame; a skinned one's from the skinning's output this frame through its list entry
// (tree_entry_corner's: they move each frame). The same numbers as tree_entry_corner's, by the same operations: the
// record keeps the entry's own corners and slot, not a copy made otherwise
bool tree_leaf_corners(uint at, out vec3 corner[3])
{
    uint slot = ltree.words[at + 15u];
    for (int k = 0; k < 3; k++)
        corner[k] = tree_word_vec3(at + 4u * uint(k));
    if (slot == TREE_NONE)
        return true;
    if (pass.owners.w == 0u)
        return false;
    uint owner = pass.owners.w + slot * 16u;
    if (table.words[owner + 12u] == TREE_NONE)
        return false;
    if (table.words[owner + 13u] != TREE_NONE)
    {
        uint entry = ltree.words[4] + 8u + ltree.words[at + 12u] * TREE_EMITTER_WORDS;
        for (int k = 0; k < 3; k++)
            corner[k] = tree_entry_corner(entry, k);
        return true;
    }
    for (int k = 0; k < 3; k++)
        corner[k] = tree_slot_world(owner, corner[k], 1.0);
    return true;
}

// a leaf's lit side's normal now: its triangle's (e1 x e2), turned where its record says its lit side (its vertices'
// normals', the side its shader draws: tree_emitter_emission's) faces against its corners' winding (word 13's 2,
// set by the leaves from the same corners: a rigid or skinned triangle keeps its winding as it moves); none where
// the triangle has no area (its light is its area's: 0)
vec3 tree_leaf_normal(uint at, vec3 e1, vec3 e2)
{
    vec3 g = cross(e1, e2);
    float length_g = length(g);
    if (!(length_g > 0.0))
        return vec3(0.0);
    g /= length_g;
    return (ltree.words[at + 13u] & 2u) != 0u ? -g : g;
}

// a leaf's light at p (n the geometric normal, shaded the bump-mapped one) for its point xi in [0, 1)^2 (uniform
// over its triangle by area: density 1 over xi), unshadowed, in the pass's units (the irradiance over pi: emission x
// cos x cos x area / (pi d^2), as lt/di.glsl's triangles); its shadow ray in origin, d, t
vec3 tree_light(uint position, vec3 p, vec3 n, vec3 shaded, vec2 xi, out vec3 origin, out vec3 d, out float t)
{
    origin = ray_origin(p, n);
    d = vec3(0.0, 0.0, 1.0);
    t = 0.0;
    if (position >= tree_built_count())
        return vec3(0.0);
    uint at = tree_at(position);
    // (its radiance: the leaf's, kept by TREE_LEAVES (tree_leaf: its words 7, 11 and 14), its material's emission at
    // the triangle's own footprint by its shader's intensity. A point of a leaf drawn by the tree stands for its
    // whole triangle (its chance is the leaf's), so its radiance is the maps' at the triangle's own footprint, their
    // mean over it: the same rule as a ray's cone (lt/material.glsl), the energy the triangle sends kept exactly (a
    // map's levels keep its mean), without the variance of a pattern's bright texels met by one point in many. That
    // evaluation is the same for every sample of the leaf (an emission does not depend on the view), so it is made
    // once a leaf a frame, as the leaf's power is, never once a sample. Asked first: a leaf of no light (a dark one,
    // whose record keeps no corners) is 0 whatever its geometry)
    vec3 radiance = vec3(tree_word_float(at + 7u), tree_word_float(at + 11u), tree_word_float(at + 14u));
    if (all(equal(radiance, vec3(0.0))))
        return vec3(0.0);
    vec3 corner[3];
    if (!tree_leaf_corners(at, corner))
        return vec3(0.0);
    float s = sqrt(xi.x), b1 = s * (1.0 - xi.y), b2 = s * xi.y;
    vec3 e1 = corner[1] - corner[0], e2 = corner[2] - corner[0], q = corner[0] + e1 * b1 + e2 * b2;
    vec3 to = q - p;
    float d2 = dot(to, to);
    if (!(d2 > 0.0))
        return vec3(0.0);
    vec3 l = to * inversesqrt(d2), normal = tree_leaf_normal(at, e1, e2);
    float emitting = dot(normal, -l), lit = dot(shaded, l);
    if (emitting <= 0.0 || lit <= 0.0 || dot(n, l) <= 0.0)
        return vec3(0.0);
    // (ending at the sampled point itself, moved off the emitter's surface by its position's floating-point error
    // only (offset_ray), so the ray never meets the emitter's own triangle and everything in front of it counts:
    // a fixture's lip, its other faces, a surface laid over it. A fixed cut short of the point let light through
    // whatever lay within it: on a10 the deck's lamps' fixtures)
    vec3 end = offset_ray(q, normal), ray = end - origin;
    float length_to = length(ray);
    t = length_to;
    d = ray / max(length_to, 1.0e-6);
    // (the receiver's cosine and 1 / d^2 over its footprint, the bump's shading by its cosine's share: no floor)
    float wide = di_hit_wide > 0.0 ? di_hit_wide : pixel_wide(p);
    float geometry = area_geometry(p, n, q, l, d2, wide) * lit / dot(n, l);
    return radiance * (emitting * 0.5 * length(cross(e1, e2)) * geometry / TREE_PI);
}

// a leaf's triangle now (its corner, edges and area; area 0 where its model is not in the scene)
float tree_leaf_triangle(uint leaf, out vec3 c0, out vec3 e1, out vec3 e2)
{
    vec3 corner[3];
    bool here = tree_leaf_corners(tree_at(leaf), corner);
    c0 = corner[0];
    e1 = corner[1] - c0;
    e2 = corner[2] - c0;
    return here ? 0.5 * length(cross(e1, e2)) : 0.0;
}

// a leaf's candidate point for p drawn by the solid angle its triangle fills seen from p (triangle_draw, as the light
// table's triangles are drawn): xi made the point's own, its density over xi returned (1: by area). Drawn by area, a
// lamp beside the surface it lights (a fixture's panel over a wall, a deck light by the floor) has light about
// 1 / d^2 at its nearest points: their candidates' weights many times the others', drawn rarely, single bright pixels
// that the reuse holds for frames; by solid angle each candidate's weight is at most the radiance by the solid angle
float tree_leaf_draw(uint leaf, vec3 p, inout vec2 xi)
{
    vec3 c0, e1, e2;
    float area = tree_leaf_triangle(leaf, c0, e1, e2);
    return area > 0.0 ? triangle_draw(c0, e1, e2, area, p, xi) : 1.0;
}

// the density over xi of a leaf's point at xi as tree_leaf_draw draws it for p
float tree_leaf_density(uint leaf, vec3 p, vec2 xi)
{
    vec3 c0, e1, e2;
    float area = tree_leaf_triangle(leaf, c0, e1, e2);
    return area > 0.0 ? triangle_density(c0, e1, e2, area, p, xi) : 1.0;
}

// how many of count candidates the tree's leaves take beside the rule's groups (their total groups_power, the
// candidates' groups' L A / pi): by their powers (the tree's root's, pi L A, as L A / pi), at least one each where
// both have light; the rest the groups'
int tree_candidates(int count, float groups_power)
{
    float power = tree_power() / (TREE_PI * TREE_PI);
    if (!(power > 0.0))
        return 0;
    if (!(groups_power > 0.0))
        return count;
    return clamp(int(floor(float(count) * power / (power + groups_power) + 0.5)), 1, count - 1);
}

#ifdef TREE_BUILDS
// ---------- the table's making (the indirect kernel's TREE draws)

// (the draw's: indirect[3] x the sub-mode, y the list's word in the hit table, z P, w a scan's step)
int tree_mode()
{
    return int(floatBitsToUint(pass.indirect[3].x)) & 15;
}

uint tree_list()
{
    return floatBitsToUint(pass.indirect[3].y);
}

uint tree_padded()
{
    return floatBitsToUint(pass.indirect[3].z);
}

uint tree_count()
{
    return table.words[tree_list()];
}

// the tree's material table: a float a material, after the nodes (2N of them)
uint tree_material_slot(uint material)
{
    return TREE_HEADER + 4u * tree_padded() + 2u * tree_count() * TREE_NODE_WORDS + material;
}

uint tree_node(uint node)
{
    return TREE_HEADER + 4u * tree_padded() + node * TREE_NODE_WORDS;
}

float tree_float(uint at)
{
    return uintBitsToFloat(ltree.words[at]);
}

void tree_set(uint at, float value)
{
    ltree.words[at] = floatBitsToUint(value);
}

vec3 tree_vec3(uint at)
{
    return vec3(tree_float(at), tree_float(at + 1u), tree_float(at + 2u));
}

void tree_set3(uint at, vec3 value)
{
    tree_set(at, value.x);
    tree_set(at + 1u, value.y);
    tree_set(at + 2u, value.z);
}

// an emitter's corner k in the world (the list's)
vec3 tree_corner(uint emitter, int k)
{
    return tree_entry_corner(tree_list() + 8u + emitter * TREE_EMITTER_WORDS, k);
}

// TREE_HEAD's item 0: the header (leaf i the list's emitter i)
// whether an emitter sends no light whatever its object's colours: an object's model material whose
// self-illumination mask (the multipurpose map's green, material_model's r0) is 0 at the evaluation every sample of
// its leaf reads (tree_light's and tree_leaf's: the triangle's middle over its own footprint), its emission base x
// mask x colour x tint x detail then 0, and no light-free offset (the double-biased add's after the reflection,
// 2 detail - 1, which no mask scales). Its samples' light is 0 (the tree's: tree_light), so
// its leaf's power is 0 every frame without its evaluation (TREE_HEAD marks it once a set: most of a lamp-bearing
// model's triangles)
bool tree_dark(uint emitter)
{
    uint entry = tree_list() + 8u + emitter * TREE_EMITTER_WORDS;
    if (tree_entry_slot(entry) == TREE_NONE || tree_entry_glow(entry))
        return false;
    uint material = table.words[entry + 11u], bits = table.words[HIT_EVALS + material * 32u + 1u];
    if ((bits & 15u) != EVAL_CLASS_MODEL ||
        ((bits & EVAL_DETAIL_AFTER_REFLECTION) != 0u && ((bits >> 6) & 3u) == 2u))
        return false;
    uint mesh = table.words[entry + 9u], primitive = table.words[entry + 10u];
    uint record = mesh << 2, attributes = table.words[record + 1u], corners = table.words[record] + primitive * 3u;
    vec2 uv[3];
    for (int k = 0; k < 3; k++)
    {
        uint first = attributes + table.words[corners + uint(k)] * 6u;
        uv[k] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
    }
    // (its colours white: the mask's zero is the colours' every product's)
    Material m = material_model(material, (uv[0] + uv[1] + uv[2]) / 3.0, uv[1] - uv[0], uv[2] - uv[0], mat3(1.0),
        vec3(0.0, 0.0, -1.0), vec3(1.0), vec3(1.0));
    return m.known && all(equal(m.emission, vec3(0.0)));
}

// TREE_HEAD's item i (once a set of emitters): leaf i's mark, 1 where it is dark (tree_dark: word 13); item 0 the
// header too
void tree_head(uint i)
{
    if (i >= tree_count())
        return;
    ltree.words[tree_node(i) + 13u] = tree_dark(i) ? 1u : 0u;
    if (i != 0u)
        return;
    ltree.words[0] = tree_count();
    ltree.words[1] = 0u;
    ltree.words[2] = 0u;
    ltree.words[3] = tree_padded();
    ltree.words[4] = tree_list();
}

// an emitter's triangle: its area (twice it in twice), its lit side's normal, its material's emission over the
// triangle (the maps' level whose texel covers it, the triangle's own coordinates' extent: the mean over it)
Material tree_emitter_emission(uint emitter, out float twice, out vec3 normal)
{
    uint entry = tree_list() + 8u + emitter * TREE_EMITTER_WORDS;
    uint mesh = table.words[entry + 9u], primitive = table.words[entry + 10u];
    vec3 a = tree_corner(emitter, 0), b = tree_corner(emitter, 1), c = tree_corner(emitter, 2);
    // (its corners' coordinates and normals, the mesh's attributes; a model's normals turned into the world)
    uint record = mesh << 2, attributes = table.words[record + 1u], corners = table.words[record] + primitive * 3u;
    vec2 uv[3];
    vec3 vertex_normal = vec3(0.0);
    for (int k = 0; k < 3; k++)
    {
        uint first = attributes + table.words[corners + uint(k)] * 6u;
        uv[k] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
        vertex_normal += unfold(unpackSnorm2x16(table.words[first + 2u]));
    }
    vec3 cross_ab = cross(b - a, c - a);
    twice = length(cross_ab);
    normal = twice > 0.0 ? cross_ab / twice : vec3(0.0, 0.0, 1.0);
    // (the side it lights: its vertices' normals', the side its shader draws; a skinned one's as its rest triangle
    // (its list's corners) has it, which the skinning keeps: its corners' winding)
    if (tree_entry_skin(entry) != TREE_NONE)
    {
        vec3 r0 = uintBitsToFloat(uvec3(table.words[entry], table.words[entry + 1u], table.words[entry + 2u]));
        vec3 r1 = uintBitsToFloat(uvec3(table.words[entry + 3u], table.words[entry + 4u], table.words[entry + 5u]));
        vec3 r2 = uintBitsToFloat(uvec3(table.words[entry + 6u], table.words[entry + 7u], table.words[entry + 8u]));
        if (dot(cross(r1 - r0, r2 - r0), vertex_normal) < 0.0)
            normal = -normal;
    }
    else if (dot(normal, tree_entry_world(entry, vertex_normal, 0.0)) < 0.0)
        normal = -normal;
    vec3 t, bt;
    float sz = normal.z >= 0.0 ? 1.0 : -1.0, fa = -1.0 / (sz + normal.z), fc = normal.x * normal.y * fa;
    t = vec3(1.0 + sz * normal.x * normal.x * fa, sz * fc, -sz * normal.x);
    bt = vec3(fc, sz + normal.y * normal.y * fa, -normal.y);
    if (!tree_entry_here(entry))
    {
        Material none;
        none.known = false;
        return none;
    }
    vec2 st = (uv[0] + uv[1] + uv[2]) / 3.0;
    if (tree_entry_glow(entry))
        return tree_glow(entry, st, uv[1] - uv[0], uv[2] - uv[0], mat3(t, bt, normal));
    return tree_entry_material(entry, st, uv[1] - uv[0], uv[2] - uv[0], mat3(t, bt, normal), -normal);
}

// an emitter's shader's intensity (rgb): its material record's (xgpu_stream.h's xgpu_world_rt_material_eval: words
// 28-30 the radiosity power x the colour of emitted light in the one unit, word 31 the tag's power), 0 where the
// shader has no radiosity power (it casts no light)
vec3 tree_given(uint emitter)
{
    uint material = table.words[tree_list() + 8u + emitter * TREE_EMITTER_WORDS + 11u], at = HIT_EVALS + material * 32u;
    if (!(uintBitsToFloat(table.words[at + 31u]) > 0.0))
        return vec3(0.0);
    return vec3(uintBitsToFloat(table.words[at + 28u]), uintBitsToFloat(table.words[at + 29u]),
        uintBitsToFloat(table.words[at + 30u]));
}

// whether leaf i's evaluation (TREE_EMIT's), its material's sum (TREE_MATERIALS') and its leaf (TREE_LEAVES') are
// kept, not made again: their inputs are this frame's what they were made from. A structure leaf's are the list's
// (its corners, mesh and material record: a new list makes every leaf again), the textures (the same: else TREE_ALL),
// and its material's animated values in this frame's copy (pass.owners.y, xgpu_stream.h's struct
// xgpu_world_rt_material_frame, its 8 words), compared with the ones TREE_KEEP kept after the last making. An
// object's material's (its entry's word 15: any entry of its material an object's, so its range's sum too) are its
// object's place, skinning and colours this frame: never kept
bool tree_still(uint i)
{
    if ((floatBitsToUint(pass.indirect[3].x) & TREE_ALL) != 0u)
        return false;
    uint entry = tree_list() + 8u + i * TREE_EMITTER_WORDS;
    if (table.words[entry + 15u] != 0u)
        return false;
    uint material = table.words[entry + 11u];
    uint frame = pass.owners.y + material * 8u, kept = tree_kept_slot(tree_padded(), tree_count(), material);
    for (uint k = 0u; k < 8u; k++)
        if (table.words[frame + k] != ltree.words[kept + k])
            return false;
    return true;
}

// TREE_KEEP's item: the list's material range r's animated values in this frame's copy, kept (tree_still's)
void tree_keep(uint r)
{
    uint list = tree_list(), ranges = list + 8u + tree_count() * TREE_EMITTER_WORDS;
    if (r >= table.words[list + 7u])
        return;
    uint material = table.words[ranges + r * 3u];
    uint frame = pass.owners.y + material * 8u, kept = tree_kept_slot(tree_padded(), tree_count(), material);
    for (uint k = 0u; k < 8u; k++)
        ltree.words[kept + k] = table.words[frame + k];
}

// TREE_EMIT's item i (every frame, first): leaf i's triangle evaluated once (tree_emitter_emission: its area, its
// normal, its material's emission), into the scratch node N + i (the nodes past the leaves, no longer a tree's: words
// 0 twice the area, 1-3 the normal, 4-6 the emission, 7 1 where the material is known), which TREE_MATERIALS and
// TREE_LEAVES read. Each emitter's evaluation its own item: TREE_MATERIALS' one item a material evaluated every
// triangle of its range in turn (b30: 1.3 ms at 1% of the multiprocessors, the light pass's one serial step), and
// TREE_LEAVES the same triangles again
void tree_emit(uint i)
{
    // (a dark leaf's: never read. TREE_LEAVES gives it no light, and TREE_MATERIALS sums only the structure's
    // ranges, whose leaves are never dark: tree_dark)
    if (i >= ltree.words[0] || ltree.words[tree_node(i) + 13u] == 1u || tree_still(i))
        return;
    float twice;
    vec3 normal;
    Material m = tree_emitter_emission(i, twice, normal);
    uint at = tree_node(ltree.words[0] + i);
    tree_set(at, twice);
    tree_set3(at + 1u, normal);
    tree_set3(at + 4u, m.emission);
    ltree.words[at + 7u] = m.known ? 1u : 0u;
}

// an emitter's evaluation (TREE_EMIT's: tree_emitter_emission's, this frame)
Material tree_emitted(uint emitter, out float twice, out vec3 normal)
{
    uint at = tree_node(ltree.words[0] + emitter);
    twice = tree_float(at);
    normal = tree_vec3(at + 1u);
    Material m;
    m.emission = tree_vec3(at + 4u);
    m.known = ltree.words[at + 7u] != 0u;
    return m;
}

// TREE_MATERIALS' item: the list's material range r (after the entries: material, first, count). Its sums in the
// range's order, each triangle's terms read (TREE_EMIT's), not evaluated
void tree_material(uint r)
{
    uint list = tree_list(), ranges = list + 8u + tree_count() * TREE_EMITTER_WORDS;
    if (r >= table.words[list + 7u])
        return;
    uint material = table.words[ranges + r * 3u], first = table.words[ranges + r * 3u + 1u],
        count = table.words[ranges + r * 3u + 2u];
    // (its leaves' inputs as they were made from: its sum kept, as they are)
    if (tree_still(first))
        return;
    // (a model's glow: its radiance what it shows, by 1, tree_entry_material's)
    if (tree_entry_slot(list + 8u + first * TREE_EMITTER_WORDS) != TREE_NONE)
    {
        tree_set(tree_material_slot(material), 1.0);
        return;
    }
    float given = 0.0, emitted = 0.0;
    for (uint k = 0u; k < count; k++)
    {
        float intensity = luminance_of(tree_given(first + k));
        if (!(intensity > 0.0))
            continue;
        float twice;
        vec3 normal;
        Material m = tree_emitted(first + k, twice, normal);
        given += twice * intensity;
        emitted += m.known ? twice * luminance_of(m.emission) : 0.0;
    }
    tree_set(tree_material_slot(material), emitted > 0.0 ? given / emitted : 0.0);
}

void tree_leaf(uint i)
{
    if (i >= ltree.words[0] || tree_still(i))
        return;
    uint emitter = i, at = tree_node(i);
    // (a dark leaf's: no light, so no evaluation)
    if (ltree.words[at + 13u] == 1u)
    {
        tree_set(at + 3u, 0.0);
        tree_set3(at + 4u, vec3(0.0));
        tree_set(at + 7u, 0.0);
        tree_set(at + 11u, 0.0);
        tree_set(at + 14u, 0.0);
        ltree.words[at + 12u] = emitter;
        return;
    }
    uint material = table.words[tree_list() + 8u + emitter * TREE_EMITTER_WORDS + 11u];
    vec3 a = tree_corner(emitter, 0), b = tree_corner(emitter, 1), c = tree_corner(emitter, 2);
    float twice;
    vec3 normal;
    Material m = tree_emitted(emitter, twice, normal);
    // (its shader's: sum A lum(I) / sum A lum(E) over its surface, TREE_MATERIALS')
    float intensity = tree_float(tree_material_slot(material));
    // (its power: pi x area x its radiance's mean over the triangle. 0 exactly where that emission is 0: every sample
    // of the leaf reads this same evaluation (tree_light's: the triangle's middle over its own footprint, a glow's
    // kept emission), so its light is 0 too (an object's triangles whose self-illumination mask is 0 there: most of
    // a lamp-bearing model's). Else never below a floor: a channel can glow where the luminance is not above 0 (a
    // detail's biased offset), and a leaf never drawn would lose that light)
    float power = m.known && intensity > 0.0 && any(notEqual(m.emission, vec3(0.0))) ?
        max(TREE_PI * 0.5 * twice * luminance_of(m.emission) * intensity, 1.0e-6 * twice) : 0.0;
    // (its record (tree_leaf_corners): its list entry's own corners (the structure's in the world, an object's in its
    // mesh's space) and slot, which the samples place this frame as tree_entry_corner does; 2 in word 13 where its lit
    // side faces against its corners' winding now (the normal's side, from these corners: tree_leaf_normal))
    uint entry = tree_list() + 8u + emitter * TREE_EMITTER_WORDS;
    for (uint k = 0u; k < 9u; k++)
        ltree.words[at + k + k / 3u] = table.words[entry + k];
    tree_set(at + 3u, power);
    ltree.words[at + 13u] = dot(cross(b - a, c - a), normal) < 0.0 ? 2u : 0u;
    ltree.words[at + 15u] = tree_entry_slot(entry);
    ltree.words[at + 12u] = emitter;
    // (its radiance for the samples (tree_light): words 7, 11 and 14; a glow's its emission at its intensity 1)
    bool glow = tree_entry_glow(tree_list() + 8u + emitter * TREE_EMITTER_WORDS);
    vec3 radiance = m.known && intensity > 0.0 ? m.emission * (glow ? 1.0 : intensity) : vec3(0.0);
    tree_set(at + 7u, radiance.r);
    tree_set(at + 11u, radiance.g);
    tree_set(at + 14u, radiance.b);
}

// TREE_SCAN's item i, step s (indirect[3].w): the sum of leaf i's power and the ones before it within 2^(s + 1),
// into half s & 1 from the other (step 0 from the leaves' powers: 0 past the tree's leaves)
float tree_scan_power(uint i)
{
    return i < ltree.words[0] ? tree_float(tree_node(i) + 3u) : 0.0;
}

void tree_scan(uint i)
{
    uint padded = tree_padded(), s = floatBitsToUint(pass.indirect[3].w), reach = 1u << s;
    uint base = tree_sums_base(padded, tree_count());
    float sum;
    if (s == 0u)
        sum = tree_scan_power(i) + (i >= 1u ? tree_scan_power(i - 1u) : 0.0);
    else
    {
        uint from = base + ((s - 1u) & 1u) * padded;
        sum = tree_float(from + i) + (i >= reach ? tree_float(from + i - reach) : 0.0);
    }
    tree_set(base + (s & 1u) * padded + i, sum);
}

// a bucket's units (the alias table's: 2^31 over P buckets)
uint tree_full(uint padded)
{
    return 1u << (31u - uint(findMSB(padded)));
}

// leaf i's weight in the alias table's units (TREE_SPLIT's first step keeps it in its bucket's word 2, which every
// later reader takes, never this again): floor(x) + 1 for a leaf with power p, x = p (K / W) its share of K units (W
// the power table's total, TREE_SCAN's), 0 without power. At least 1: a leaf with light, however little, is drawn
// (its light near a surface can be the surface's light). The m sum to at most 2^31, the table's units, whatever the
// floats: m <= x + 1, and sum x <= K (1 + u)(1 + 5u) / (1 - log2(P) u) with u = 2^-24 (the product's rounding, the
// quotient's 2.5 ulp (the Vulkan specification's precision of OpFDiv), and W's own error, a sum of nonnegative
// terms by a tree of log2 P additions each rounded: within log2(P) u / (1 - log2(P) u) of the true sum, Higham,
// "Accuracy and Stability of Numerical Algorithms", 2002, section 4.2), under K (1 + (log2(P) + 7) u) for P up to
// 2^24, so K = 2^31 - 256 r with 256 r at least P (the + 1s) and (log2(P) + 8) 2^31 u = (log2(P) + 8) 128: K a
// float exactly (2^23 - r significant bits, by 2^8). What is left over (about P / 2 units: P / 2^32 of the whole)
// is no leaf's
uint tree_units(float power, float total, uint padded)
{
    if (!(power > 0.0))
        return 0u;
    uint r = (padded + (uint(findMSB(padded)) + 8u) * 128u + 255u) / 256u;
    float scale = float((1u << 23) - r) * 256.0 / total;
    return uint(floor(power * scale)) + 1u;
}

// the half the split's last step wrote (its log2 P + 1 steps, step s into half s & 1)
uint tree_split_half(uint padded)
{
    return uint(findMSB(padded)) & 1u;
}

// TREE_SPLIT's item i, step s (indirect[3].w, 0 to log2 P): the split's prefix sums, small leaves' deficits (a
// bucket's units less m, where m is at most a bucket's) and large leaves' surpluses (m less a bucket's), each item's
// up to and with it, into half s & 1 from the other. Step 0 the item's own, from its units (tree_units, made here
// once and kept in its bucket's word 2: the sums and the table read the one number); then Hillis and Steele's steps,
// step s each item's sum with i - 2^(s - 1)'s, on integers (exact: every sum at most 2^31)
void tree_split(uint i)
{
    uint padded = tree_padded(), s = floatBitsToUint(pass.indirect[3].w);
    uint to = tree_split_base(padded, tree_count(), s & 1u) + 2u * i;
    uvec2 sum;
    if (s == 0u)
    {
        uint full = tree_full(padded), m = tree_units(tree_scan_power(i), tree_power(), padded);
        ltree.words[tree_bucket(i) + 2u] = m;
        sum = m <= full ? uvec2(full - m, 0u) : uvec2(0u, m - full);
    }
    else
    {
        uint from = tree_split_base(padded, tree_count(), (s - 1u) & 1u), reach = 1u << (s - 1u);
        sum = uvec2(ltree.words[from + 2u * i], ltree.words[from + 2u * i + 1u]);
        if (i >= reach)
            sum += uvec2(ltree.words[from + 2u * (i - reach)], ltree.words[from + 2u * (i - reach) + 1u]);
    }
    ltree.words[to] = sum.x;
    ltree.words[to + 1u] = sum.y;
}

// the first item whose split sum (part 0 the deficits', 1 the surpluses') is at least v; P where none is
uint tree_split_first(uint split, uint part, uint v)
{
    uint low = 0u, high = tree_padded();
    while (low < high)
    {
        uint middle = (low + high) >> 1;
        if (ltree.words[split + 2u * middle + part] >= v)
            high = middle;
        else
            low = middle + 1u;
    }
    return low;
}

// TREE_ALIAS's item j: bucket j (its threshold and alias; its units TREE_SPLIT's), from the split's sums alone, as
// the sweep would make it (Hubschle-Schneider and Sanders' parallel split: each bucket on its own). With F a
// bucket's units, D(a) the small leaves' deficits before small leaf a and S(b) the large leaves' surpluses before
// large leaf b (b's own not counted), in the items' order:
// - small leaf a keeps m_a and sends F - m_a to the large leaf b with S(b) <= D(a) < S(b + 1): the first item whose
//   surplus sum passes D(a) (only a large leaf's raises it);
// - large leaf b keeps F + S(b + 1) - D(a*), a* the first small leaf with D(a*) >= S(b + 1) (the first item whose
//   deficit sum reaches it: the sums are flat between small leaves), and sends the rest, D(a*) - S(b + 1), to the
//   next large leaf (the first item whose surplus sum passes S(b + 1): every large leaf has a surplus, m > F).
// Each large leaf's buckets then hold exactly m_b: its own F + S(b + 1) - D(a*(b)), the small leaves a*(b - 1) up to
// a*(b) sending D(a*(b)) - D(a*(b - 1)), and the large leaf before sending D(a*(b - 1)) - S(b): F + S(b + 1) - S(b) =
// m_b (for the first, a*(b - 1) = 0 and S(b) = 0). Each kept share is in 0 to F: D(a*) >= S(b + 1), and D(a*) <
// S(b + 1) + F, the small leaf before a* below it by at most its own deficit. The deficits' total is at least the
// surpluses' (the m sum to at most 2^31, P F), so a* is always found; what the surpluses cannot take (the small
// leaves past the last large leaf's reach, the last large leaf's rest) is the units no leaf holds (TREE_NONE)
void tree_alias(uint j)
{
    uint padded = tree_padded(), at = tree_bucket(j);
    uint full = tree_full(padded), m = ltree.words[at + 2u];
    // (one leaf: every unit its own, no split made (no step of the scan))
    if (padded == 1u)
    {
        m = tree_scan_power(0u) > 0.0 ? full : 0u;
        ltree.words[at] = m;
        ltree.words[at + 1u] = TREE_NONE;
        ltree.words[at + 2u] = m;
        return;
    }
    uint split = tree_split_base(padded, tree_count(), tree_split_half(padded));
    uint alias, kept;
    if (m <= full)
    {
        kept = m;
        alias = tree_split_first(split, 1u, (j > 0u ? ltree.words[split + 2u * (j - 1u)] : 0u) + 1u);
    }
    else
    {
        // (a* is always found, as above; the min only keeps the read inside the sums)
        uint reach = ltree.words[split + 2u * j + 1u], a = tree_split_first(split, 0u, reach);
        kept = full + reach - ltree.words[split + 2u * min(a, padded - 1u)];
        alias = tree_split_first(split, 1u, reach + 1u);
    }
    ltree.words[at] = kept;
    ltree.words[at + 1u] = alias < padded ? alias : TREE_NONE;
}

// a visibility test's counts (the draw set's, xgpu_vulkan.c's samples: xgpu_vulkan_visibility_counter_take), which
// TREE_RAYS adds to
layout(set = 0, binding = 4, std430) coherent buffer VisibilityCounts
{
    uint counts[];
} visibility_counts;

// TREE_RAYS' item i (xgpu_stream.h's VISIBILITY_RAYS, xgpu_vulkan_lt_indirect_rays: indirect[0] the eye and the
// width, [1] the first point and the counter's word, [2] a pixel's step across and the height, [3].yzw a pixel's step
// down): the ray from the eye to its pixel's point, counted where nothing of the scene stops it before the point (a
// lens flare's occlusion test, each pixel of its rectangle a ray: the scene leaves out the level's glass, so it sees
// through it; the eye's own body left out, as its primary rays leave it out: MASK_AO)
void tree_rays(uint i)
{
    uint width = floatBitsToUint(pass.indirect[0].w), height = floatBitsToUint(pass.indirect[2].w);
    if (width == 0u || i >= width * height)
        return;
    vec3 eye = pass.indirect[0].xyz;
    vec3 point = pass.indirect[1].xyz + pass.indirect[2].xyz * float(i % width) +
        pass.indirect[3].yzw * float(i / width);
    vec3 to = point - eye;
    float t = length(to);
    if (!(t > 0.0))
        return;
    if (visible_from(eye, to / t, t, -1, 0xffffffffu, 0xffffffffu, MASK_AO) > 0.0)
        atomicAdd(visibility_counts.counts[floatBitsToUint(pass.indirect[1].w)], 1u);
}

// TREE's texel: its item, the pixel's index across the draw's rows (TREE_WIDTH a row)
#define TREE_WIDTH 1024
void tree_main(ivec2 pixel)
{
    uint i = uint(pixel.y) * uint(TREE_WIDTH) + uint(pixel.x);
    int mode = tree_mode();
    if (mode == TREE_HEAD)
        tree_head(i);
    else if (mode == TREE_EMIT)
        tree_emit(i);
    else if (mode == TREE_LEAVES)
        tree_leaf(i);
    else if (mode == TREE_MATERIALS)
        tree_material(i);
    else if (mode == TREE_RAYS)
        tree_rays(i);
    else if (mode == TREE_SCAN)
    {
        if (i < tree_padded())
            tree_scan(i);
    }
    else if (mode == TREE_SPLIT)
    {
        if (i < tree_padded())
            tree_split(i);
    }
    else if (mode == TREE_ALIAS)
    {
        if (i < tree_padded())
            tree_alias(i);
    }
    else if (mode == TREE_KEEP)
        tree_keep(i);
}
#endif
