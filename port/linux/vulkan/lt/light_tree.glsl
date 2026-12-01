// The light tree (~/dev/rt2-material-pass.md section 5, M5): a bounding-volume hierarchy over the level's emissive
// triangles, each node with its power, its box and its orientation cone (Conty Estevez and Kulla, "Importance
// Sampling of Many Lights with Adaptive Tree Splitting", 2018; Moreau et al., "Dynamic Many-Light Sampling for
// Real-Time Ray Tracing", 2019/2022), in the hit set's storage buffer at binding 3 (xgpu_vulkan_rt.c's
// xgpu_vulkan_rt_light_tree), built and refit by the indirect kernel's TREE draws (xgpu_vulkan_lt_indirect.c's
// indirect_light_tree), a texel an item:
//
// - TREE_CODES (once a set of emitters): each emitter's Morton code (its triangle's middle in the list's box, 10 bits
//   an axis) and its index, the list padded with the largest code to a power of two;
// - TREE_SORT: one step (j, k) of a bitonic sort of the codes, from one half of the codes' room into the other;
// - TREE_BUILD: the tree's shape from the sorted codes (Karras, "Maximizing Parallelism in the Construction of BVHs,
//   Octrees, and k-d Trees", 2012): internal node i (node N + i) splits its range where the codes' common prefix
//   ends; each node's children and its children's parent; the header;
// - TREE_MATERIALS (every frame, before the leaves): each emitting shader's normalization (its list's triangles of
//   one material together, xgpu_vulkan_rt_emitters' ranges): sum A lum(I) over sum A lum(E) of its triangles that
//   have an intensity, kept in the tree's material table (TREE_MATERIAL_TABLE + material);
// - TREE_LEAVES (every frame): each leaf's triangle's power from its material's emission (lt/material.glsl's
//   evaluation at the triangle's middle, over the triangle's own footprint: the map's level whose texel covers it, so
//   its mean), pi x area x the emission's luminance (one-sided: a Lambertian emitter's exitance), its box, and its
//   cone (its normal, theta_o 0, theta_e pi / 2);
// - TREE_REFIT (every frame, after the leaves): each leaf climbs to the root, a node made by the second of its
//   children to arrive (a stamp a frame exchanged at the node: the first to arrive stops), its box the children's,
//   its power their sum, its cone their cones' union (Conty Estevez and Kulla's appendix).
// The emitters' list (xgpu_vulkan_rt.c's xgpu_vulkan_rt_emitters, in the hit table at the list's word): 8 words (the
// count, the box's low corner and its size), then TREE_EMITTER_WORDS an emitter (its corners, its mesh, its triangle,
// its material, its instance's owner, its slot, whether it is an object's additive part's glow (tree_glow), 1 spare
// word; its shader's intensity is its material record's,
// tree_given). The structure's emitters (owner 0, slot TREE_NONE) have their corners in the world; a rigid object's
// (each triangle of its node's mesh whose model material glows on it: its self-illumination colour not black) in its
// mesh's space (a skinned one's rest corners, its corners this frame the skinning's output), placed each frame by its
// slot's instance (tree_entry_corner), its radiance its material's emission
// as drawn (tree_entry_material). The shape is built again when the set of emitters changes, refit every frame.
//
// An emitter's radiance (the one unit, as every light's): its material's evaluated emission there, the
// self-illumination map's pattern and colour, normalized over the shader's surface (the area-weighted mean of its
// triangles' emission), by its shader's intensity: L(x) = E(x) x lum(I) / lum(mean E), so the shader's surface
// sends exactly the light its intensity gives it (sum A lum(L) = sum A lum(I)), the pattern deciding where. A self-illumination map is display-referred
// (capped at white: a lamp's pattern and colour, not its intensity); the shader's radiosity power and colour of
// emitted light are the designer's physical intensity for it, what the lightmap was baked with (an emissive texture
// times an emissive intensity, as physically based engines author emitters). The intensity is the shader's material
// record's (tree_given: the radiosity power by the colour of emitted light); a shader with no radiosity power
// lights nothing (its intensity 0). The tree's words: TREE_HEADER (the count N, the root, the codes' sorted half, the padded
// count P, the list's word), the codes' two halves (P pairs: code, emitter), then 2N - 1 nodes of 16 words (0-2 the box's low corner,
// 3 the power, 4-6 its high corner, 7 theta_o, 8-10 the cone's axis, 11 theta_e, 12 the left child (a leaf: its
// emitter), 13 the right (a leaf: TREE_NONE), 14 the parent (the root: TREE_NONE), 15 the refit's stamp): the leaves
// 0 to N - 1 in the codes' order, the internal nodes N to 2N - 2, the root N (a single leaf: 0).
//
// Sampling (tree_pick, lt/di.glsl's level light sources' candidates): from the root, a child by its importance at the
// shading point (its power by the cosine bounds its cone and box allow at both ends over the squared distance:
// Conty Estevez and Kulla's), down to a leaf, the product of the choices its chance; a point of its triangle by the
// solid angle it fills (tree_leaf_draw); its light (tree_light) its material's emission there, evaluated at the shadow ray's footprint. A leaf is
// the candidate set's row DI_TREE_ROW + its place in the tree (the same until the tree is built again). The pass's
// draws read the tree its last draw built and refit (the indirect kernel's, after the direct light's): a buffer
// not yet built is the hit table's stand-in, whose word 0 (mesh 0's record, never a mesh) says no emitter.

// (coherent only in the kernel that builds and refits it, whose refit's children meet at their parent through it (a
// coherent buffer's loads are made where every invocation sees each other's stores: past the multiprocessor's own
// cache, at the device's); the kernels that only sample it read it as a constant buffer for their draw, readonly,
// cached where they run: a walk's dependent reads at the cache's latency, not the device's)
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

#define TREE_CODES 0
#define TREE_SORT 1
#define TREE_BUILD 2
#define TREE_LEAVES 3
#define TREE_REFIT 4
#define TREE_MATERIALS 5
#define TREE_RAYS 6
#define TREE_SCAN 7
#define TREE_GUIDE 8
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

// the root's power (0 no tree)
float tree_power()
{
    return tree_built_count() > 0u ? tree_word_float(tree_at(ltree.words[1]) + 3u) : 0.0;
}

// (xgpu_stream.h's XGPU_WORLD_RT_MATERIALS: the tree's material table's length)
#define TREE_MATERIAL_TABLE 4096u

// ---------- the leaves' power table (TREE_SCAN and TREE_GUIDE, every frame after the leaves): a leaf in O(1)
//
// A candidate's leaf is drawn by its power alone: the leaves' powers' prefix sums (the cumulative distribution,
// TREE_SCAN's steps: Hillis and Steele's scan, each step i's sum with i - 2^s's) and a guide table over them (the
// cutpoint method, Chen and Asau 1974: P buckets, bucket j the first leaf whose sum passes j / P of the total), so a
// draw is one bucket and on average about one step from it, and a leaf's chance its own sum's step over the total,
// one read: no walk of the tree's levels (17 dependent pairs of node reads a draw on b30, ~7 draws a pixel's
// direct light). The view's spatial importance the tree's walk gave is the reservoirs' reuse's (lt/di.glsl's temporal
// and spatial merges). The words: after the leaves' map, 16-byte aligned, the sums' two halves (P floats each; the
// last step's half the sums) and the guide (P words)
uint tree_sums_base(uint padded, uint count)
{
    return (TREE_HEADER + 4u * padded + 2u * count * TREE_NODE_WORDS + TREE_MATERIAL_TABLE + count + 3u) & ~3u;
}

// the half the scan's last step wrote (its log2 P steps, step s into half s & 1)
uint tree_sums_half(uint padded)
{
    return uint(findMSB(padded) - 1) & 1u;
}

// a leaf drawn by u: its place in the tree (-1 none), its chance (its power's share, as the sums have it)
int tree_pick(vec3 p, vec3 shaded, float u, out float chance)
{
    chance = 0.0;
    uint n = tree_built_count();
    if (n == 0u)
        return -1;
    if (n == 1u)
    {
        chance = 1.0;
        return 0;
    }
    uint padded = ltree.words[3], base = tree_sums_base(padded, table.words[ltree.words[4]]);
    uint sums = base + tree_sums_half(padded) * padded;
    float total = tree_word_float(sums + n - 1u);
    if (!(total > 0.0))
        return -1;
    float x = u * total;
    // (from the bucket's first leaf to the first whose sum passes x: the guide only says where to begin)
    uint i = min(ltree.words[base + 2u * padded + min(uint(u * float(padded)), padded - 1u)], n - 1u);
    while (i > 0u && tree_word_float(sums + i - 1u) > x)
        i--;
    while (i < n - 1u && tree_word_float(sums + i) <= x)
        i++;
    float below = i > 0u ? tree_word_float(sums + i - 1u) : 0.0;
    chance = (tree_word_float(sums + i) - below) / total;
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

// a point (w 1) or direction (w 0) of an entry's mesh in the world
vec3 tree_entry_world(uint entry, vec3 v, float w)
{
    uint slot = tree_entry_slot(entry);
    if (slot == TREE_NONE || pass.owners.w == 0u)
        return v;
    uint at = pass.owners.w + slot * 16u;
    vec4 x = vec4(v, w);
    return vec3(dot(uintBitsToFloat(uvec4(table.words[at], table.words[at + 1u], table.words[at + 2u],
        table.words[at + 3u])), x), dot(uintBitsToFloat(uvec4(table.words[at + 4u], table.words[at + 5u],
        table.words[at + 6u], table.words[at + 7u])), x), dot(uintBitsToFloat(uvec4(table.words[at + 8u],
        table.words[at + 9u], table.words[at + 10u], table.words[at + 11u])), x));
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

// a glow leaf's emission, kept in its word 15 by TREE_LEAVES (tree_leaf) for the samples that draw it: the glow's
// draw is run once a leaf a frame, at the triangle's middle over its own footprint, which is where and how a sample of
// the leaf reads it (tree_light), never once a sample, so the passes that sample the tree hold none of its code. Its
// display value (0 to 1, glow_run's, before the ^2.2) 10 bits a channel: finer than the 8 bits a channel of the
// framebuffer the game's draw lands in
uint tree_glow_pack(vec3 emission)
{
    uvec3 c = uvec3(clamp(pow(max(emission, vec3(0.0)), vec3(1.0 / 2.2)), 0.0, 1.0) * 1023.0 + 0.5);
    return c.r | (c.g << 10) | (c.b << 20);
}

vec3 tree_glow_unpack(uint word)
{
    return pow(vec3(uvec3(word, word >> 10, word >> 20) & 1023u) / 1023.0, vec3(2.2));
}

// an entry's material at base coordinates st (the mesh's) over the footprint dx, dy: an environment shader's (the
// structure's), or a model's with its object's colours this frame (lt/material.glsl's instance_colours at
// pass.owners.z, the scene's copy; material_model). Never a glow's (tree_entry_glow): its draw is run by the leaves
// alone (tree_emitter_emission's tree_glow), its samples read what they kept (tree_glow_unpack). A model's glow has no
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

// a leaf's lit side's normal now: its triangle's (e1 x e2) on the side its leaf's cone faces (tree_leaf's: its
// vertices' normals'), which a moving model's corners keep
vec3 tree_leaf_normal(uint at, vec3 e1, vec3 e2)
{
    vec3 g = cross(e1, e2);
    float length_g = length(g);
    if (!(length_g > 0.0))
        return tree_word_vec3(at + 8u);
    g /= length_g;
    return dot(g, tree_word_vec3(at + 8u)) < 0.0 ? -g : g;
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
    uint at = tree_at(position), emitter = ltree.words[at + 12u];
    uint entry = ltree.words[4] + 8u + emitter * TREE_EMITTER_WORDS;
    if (!tree_entry_here(entry))
        return vec3(0.0);
    vec3 corner[3];
    for (int k = 0; k < 3; k++)
        corner[k] = tree_entry_corner(entry, k);
    uint mesh = table.words[entry + 9u], primitive = table.words[entry + 10u];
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
    uint record = mesh << 2, attributes = table.words[record + 1u], corners = table.words[record] + primitive * 3u;
    vec2 uv[3];
    for (int k = 0; k < 3; k++)
    {
        uint first = attributes + table.words[corners + uint(k)] * 6u;
        uv[k] = vec2(uintBitsToFloat(table.words[first]), uintBitsToFloat(table.words[first + 1u]));
    }
    vec2 st = (uv[0] + uv[1] + uv[2]) / 3.0;
    // (the emitter's maps at the footprint the sample stands for: a point of a leaf drawn by the tree stands for its
    // whole triangle (its chance is the leaf's), so its radiance is the maps' at the triangle's own footprint, their
    // mean over it: the same rule as a ray's cone (lt/material.glsl), the energy the triangle sends kept exactly (a
    // map's levels keep its mean), without the variance of a pattern's bright texels met by one point in many)
    vec2 dx = uv[1] - uv[0], dy = uv[2] - uv[0];
    vec3 emission;
    float intensity;
    if (tree_entry_glow(entry))
    {
        // (a glow's: its leaf's kept emission (tree_glow_pack), at its intensity 1 (tree_material's); 0 where its
        // instance had no glow)
        emission = tree_glow_unpack(ltree.words[at + 15u]);
        intensity = 1.0;
    }
    else
    {
        float sz = normal.z >= 0.0 ? 1.0 : -1.0, fa = -1.0 / (sz + normal.z), fc = normal.x * normal.y * fa;
        mat3 frame = mat3(vec3(1.0 + sz * normal.x * normal.x * fa, sz * fc, -sz * normal.x),
            vec3(fc, sz + normal.y * normal.y * fa, -normal.y), normal);
        Material m = tree_entry_material(entry, st, dx, dy, frame, l);
        // (its pattern by its shader's intensity over the pattern's mean: the leaf's word 15, tree_leaf's)
        intensity = tree_word_float(at + 15u);
        if (!m.known)
            return vec3(0.0);
        emission = m.emission;
    }
    if (!(intensity > 0.0))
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
    return emission * (intensity * emitting * 0.5 * length(cross(e1, e2)) * geometry / TREE_PI);
}

// ---------- the cosine ray's candidate (lt/di.glsl's di_ris: one technique more beside the tree's and the groups')
//
// Each pixel traces one cosine-distributed ray a frame, and an emitter the ray meets first is a candidate of the
// pixel's RIS, combined with the tree's and the groups' by
// Talbot's multi-sample MIS with the balance heuristic (Talbot, Cline and Egbert, "Importance Resampling for Global
// Illumination", 2005; as RTXDI takes its BRDF rays' hits): each candidate y's weight is its target over
// sum_j M_j p_j(y), every technique's density at y by its count, in one measure (a leaf and its point xi: the tree's
// chance of the leaf by 1, the ray's density cos_x / pi x cos_y x area / d^2). The ray's density at y holds its
// visibility from the ray's origin; the shadow ray of the pixel's sample starts at that origin too
// (ray_origin) and sees the scene as the ray does (visible_by's exclusions and alpha tests), so wherever a sample
// lights the pixel the unshadowed density is the exact one: the weights sum to 1 over the techniques that can draw
// it, and the estimate is unbiased. The ray is its pixel's alone (M = 1): at another pixel its density would need
// its origin's visibility of every other candidate.

// an emitter's word in the tree's map from the list's emitters to their leaves (after the material table: tree_leaf
// writes it)
uint tree_leaf_slot(uint padded, uint count, uint emitter)
{
    return TREE_HEADER + 4u * padded + 2u * count * TREE_NODE_WORDS + TREE_MATERIAL_TABLE + emitter;
}

// the list's emitter of a triangle (its mesh, its triangle, its material, its instance's owner, 0 the structure: the
// list's order, a material's together, then by triangle, mesh and owner, xgpu_vulkan_rt.c's rt_emitters_by_material),
// -1 none
int tree_emitter_of(uint mesh, uint triangle, uint material, uint owner)
{
    uint list = ltree.words[4], count = table.words[list], ranges = list + 8u + count * TREE_EMITTER_WORDS;
    uint number = table.words[list + 7u];
    for (uint r = 0u; r < number; r++)
    {
        if (table.words[ranges + 3u * r] != material)
            continue;
        uint first = table.words[ranges + 3u * r + 1u], end = first + table.words[ranges + 3u * r + 2u];
        uint low = first, high = end;
        while (low < high)
        {
            uint middle = (low + high) >> 1, e = list + 8u + middle * TREE_EMITTER_WORDS;
            uint t = table.words[e + 10u], m = table.words[e + 9u], o = table.words[e + 12u];
            if (t < triangle || (t == triangle && (m < mesh || (m == mesh && o < owner))))
                low = middle + 1u;
            else
                high = middle;
        }
        uint e = list + 8u + low * TREE_EMITTER_WORDS;
        return low < end && table.words[e + 10u] == triangle && table.words[e + 9u] == mesh &&
            table.words[e + 12u] == owner ? int(low) : -1;
    }
    return -1;
}

// a leaf's chance of being drawn by tree_pick (its sum's step over the total)
float tree_leaf_chance(uint leaf, vec3 p, vec3 shaded)
{
    uint n = tree_built_count();
    if (leaf >= n)
        return 0.0;
    if (n == 1u)
        return 1.0;
    uint padded = ltree.words[3];
    uint sums = tree_sums_base(padded, table.words[ltree.words[4]]) + tree_sums_half(padded) * padded;
    float total = tree_word_float(sums + n - 1u);
    if (!(total > 0.0))
        return 0.0;
    float below = leaf > 0u ? tree_word_float(sums + leaf - 1u) : 0.0;
    return (tree_word_float(sums + leaf) - below) / total;
}

// a leaf's point for xi (tree_light's), its triangle's area (0 where its model is not in the scene) and its lit
// side's normal (tree_light's)
vec3 tree_leaf_point(uint leaf, vec2 xi, out float area, out vec3 normal)
{
    uint entry = ltree.words[4] + 8u + ltree.words[tree_at(leaf) + 12u] * TREE_EMITTER_WORDS;
    vec3 corner[3];
    for (int k = 0; k < 3; k++)
        corner[k] = tree_entry_corner(entry, k);
    vec3 e1 = corner[1] - corner[0], e2 = corner[2] - corner[0];
    area = tree_entry_here(entry) ? 0.5 * length(cross(e1, e2)) : 0.0;
    normal = tree_leaf_normal(tree_at(leaf), e1, e2);
    float s = sqrt(xi.x);
    return corner[0] + e1 * (s * (1.0 - xi.y)) + e2 * (s * xi.y);
}

// a leaf's triangle now (its corner, edges and area; area 0 where its model is not in the scene)
float tree_leaf_triangle(uint leaf, out vec3 c0, out vec3 e1, out vec3 e2)
{
    uint entry = ltree.words[4] + 8u + ltree.words[tree_at(leaf) + 12u] * TREE_EMITTER_WORDS;
    c0 = tree_entry_corner(entry, 0);
    e1 = tree_entry_corner(entry, 1) - c0;
    e2 = tree_entry_corner(entry, 2) - c0;
    return tree_entry_here(entry) ? 0.5 * length(cross(e1, e2)) : 0.0;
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

// the cosine ray's density (from origin o about the geometric normal n) of a leaf's point at xi, in the candidates'
// measure (a leaf and its xi): cos_x / pi by the solid angle's change, cos_y x area / d^2; 0 where it cannot meet it:
// an object's additive part's (a glow entry: its GLOW instance's mask is no ray's, so the cosine ray never meets it,
// and the tree's technique alone draws it, its weight 1)
float tree_cosine_density(uint leaf, vec2 xi, vec3 o, vec3 n)
{
    if (leaf >= tree_built_count())
        return 0.0;
    if (table.words[ltree.words[4] + 8u + ltree.words[tree_at(leaf) + 12u] * TREE_EMITTER_WORDS + 14u] != 0u)
        return 0.0;
    float area;
    vec3 normal;
    vec3 to = tree_leaf_point(leaf, xi, area, normal) - o;
    float d2 = dot(to, to);
    if (!(d2 > 0.0))
        return 0.0;
    vec3 l = to * inversesqrt(d2);
    float c = dot(n, l), e = dot(normal, -l);
    return c > 0.0 && e > 0.0 ? c / TREE_PI * e * area / d2 : 0.0;
}

// the cosine ray from o about n for u: the leaf its first hit is (-1 none: no emitter, or nothing met) and the hit's
// point as the leaf's xi (the inverse of tree_light's map: s = b1 + b2, xi = (s^2, b2 / s)), the scene as a shadow
// ray sees it (visible_by's mask, exclusions and alpha tests)
int tree_cosine_candidate(vec3 o, vec3 n, vec2 u, int receiver, out vec2 xi)
{
    xi = vec2(0.0);
    if (tree_built_count() == 0u)
        return -1;
    vec2 disk = concentric(u);
    float sz = n.z >= 0.0 ? 1.0 : -1.0, fa = -1.0 / (sz + n.z), fc = n.x * n.y * fa;
    vec3 t = vec3(1.0 + sz * n.x * n.x * fa, sz * fc, -sz * n.x), b = vec3(fc, sz + n.y * n.y * fa, -n.y);
    vec3 d = normalize(t * disk.x + b * disk.y + n * sqrt(max(1.0 - dot(disk, disk), 0.0)));
    vec2 cone = vec2(pixel_wide(o), 0.0);
    rayQueryEXT q;
    // (unbounded: the float's largest. The objects' opaque geometry stops it in the hardware: where the nearest hit is
    // the receiver's own, walked again in the scene's twin, as lt/indirect.glsl's trace is)
    for (uint walk = 0u; walk < 2u; walk++)
    {
        if (walk == 0u)
            rayQueryInitializeEXT(q, scene, 0u, MASK_SHADOW, o, 0.0, d, uintBitsToFloat(0x7f7fffffu));
        else
            rayQueryInitializeEXT(q, scene_candidates, 0u, MASK_SHADOW, o, 0.0, d, uintBitsToFloat(0x7f7fffffu));
        while (rayQueryProceedEXT(q))
        {
            int candidate = rayQueryGetIntersectionInstanceCustomIndexEXT(q, false);
            if ((candidate == 0 || candidate != receiver) && alpha_passes(q, d, cone))
                rayQueryConfirmIntersectionEXT(q);
        }
        if (rayQueryGetIntersectionTypeEXT(q, true) == gl_RayQueryCommittedIntersectionNoneEXT)
            return -1;
        int nearest = rayQueryGetIntersectionInstanceCustomIndexEXT(q, true);
        if (nearest == 0 || nearest != receiver)
            break;
    }
    // (the structure's triangle, or an object's: its owner the instance's custom index)
    uint owner = uint(rayQueryGetIntersectionInstanceCustomIndexEXT(q, true));
    uint mesh = uint(rayQueryGetIntersectionInstanceShaderBindingTableRecordOffsetEXT(q, true)) & (HIT_MESHES - 1u);
    uint record = mesh << 2;
    uint triangle = uint(rayQueryGetIntersectionPrimitiveIndexEXT(q, true)) +
        (rayQueryGetIntersectionGeometryIndexEXT(q, true) == 1 ? table.words[record + 3u] : 0u);
    uint material_word = table.words[table.words[record + 2u] + (triangle >> 1)];
    int emitter = tree_emitter_of(mesh, triangle, (material_word >> ((triangle & 1u) << 4)) & 0xFFFFu, owner);
    if (emitter < 0)
        return -1;
    vec2 bary = rayQueryGetIntersectionBarycentricsEXT(q, true);
    float s = bary.x + bary.y;
    xi = vec2(s * s, s > 0.0 ? bary.y / s : 0.0);
    uint leaf = ltree.words[tree_leaf_slot(ltree.words[3], table.words[ltree.words[4]], uint(emitter))];
    return leaf == TREE_NONE ? -1 : int(leaf);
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
// ---------- the tree's build and refit (the indirect kernel's TREE draws)

// (the draw's: indirect[3] x the sub-mode | the codes' half read << 4, y the list's word in the hit table, z P, w a
// sort step's log2 j | log2 k << 8; the frame's number, indirect[2].x, the refit's stamp)
int tree_mode()
{
    return int(floatBitsToUint(pass.indirect[3].x)) & 15;
}

uint tree_half()
{
    return floatBitsToUint(pass.indirect[3].x) >> 4;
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

uint tree_code_word(uint half_index, uint i)
{
    return TREE_HEADER + half_index * 2u * tree_padded() + 2u * i;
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

// a 10-bit value's bits spread three apart
uint tree_spread(uint v)
{
    v = (v * 0x00010001u) & 0xFF0000FFu;
    v = (v * 0x00000101u) & 0x0F00F00Fu;
    v = (v * 0x00000011u) & 0xC30C30C3u;
    v = (v * 0x00000005u) & 0x49249249u;
    return v;
}

// whether an emitter sends no light whatever its object's colours: an object's model material whose
// self-illumination mask (the multipurpose map's green, material_model's r0) is 0 at the evaluation every sample of
// its leaf reads (tree_light's and tree_leaf's: the triangle's middle over its own footprint), its emission base x
// mask x colour x tint x detail then 0, and no light-free offset (the double-biased add's after the reflection,
// 2 detail - 1, which no mask scales). Its samples' light is 0 (the tree's and the cosine ray's: tree_light), so the
// tree leaves it out (tree_codes): every walk a level shorter for each halving of the leaves, and the candidates
// the power's floor gave it (tree_leaf) go to emitters that light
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

void tree_codes(uint i)
{
    uint n = tree_count(), at = tree_code_word(0u, i);
    // (the map from the list's emitters to their leaves: none until the leaves say, a dark emitter's never)
    if (i < n)
        ltree.words[tree_leaf_slot(tree_padded(), n, i)] = TREE_NONE;
    if (i >= n || tree_dark(i))
    {
        ltree.words[at] = TREE_NONE;
        ltree.words[at + 1u] = i;
        return;
    }
    uint list = tree_list();
    vec3 low = vec3(uintBitsToFloat(table.words[list + 1u]), uintBitsToFloat(table.words[list + 2u]),
        uintBitsToFloat(table.words[list + 3u]));
    vec3 size = vec3(uintBitsToFloat(table.words[list + 4u]), uintBitsToFloat(table.words[list + 5u]),
        uintBitsToFloat(table.words[list + 6u]));
    vec3 middle = (tree_corner(i, 0) + tree_corner(i, 1) + tree_corner(i, 2)) / 3.0;
    uvec3 q = uvec3(clamp((middle - low) / max(size, vec3(1.0e-6)) * 1024.0, vec3(0.0), vec3(1023.0)));
    // (TREE_NONE is the padding's: a real code is below 2^30)
    ltree.words[at] = (tree_spread(q.x) << 2) | (tree_spread(q.y) << 1) | tree_spread(q.z);
    ltree.words[at + 1u] = i;
}

// a bitonic sort's step: element i and its partner i ^ j, the k-sequences ascending where i & k is 0
void tree_sort(uint i)
{
    uint step = floatBitsToUint(pass.indirect[3].w), j = 1u << (step & 255u), k = 1u << (step >> 8);
    uint from = tree_half(), partner = i ^ j;
    uint a = tree_code_word(from, i), b = tree_code_word(from, partner);
    uvec2 mine = uvec2(ltree.words[a], ltree.words[a + 1u]), theirs = uvec2(ltree.words[b], ltree.words[b + 1u]);
    // (the order: by code, then by emitter, so equal codes sort the same every time)
    bool mine_first = mine.x < theirs.x || (mine.x == theirs.x && mine.y < theirs.y);
    bool ascending = (i & k) == 0u, low = i < partner;
    uvec2 kept = (low == ascending) == mine_first ? mine : theirs;
    uint to = tree_code_word(1u - from, i);
    ltree.words[to] = kept.x;
    ltree.words[to + 1u] = kept.y;
}

// the sorted codes' common prefix of leaves a and b (their indices' where the codes are equal); -1 off the range
int tree_delta(int a, int b, int n, uint sorted)
{
    if (b < 0 || b >= n)
        return -1;
    uint ca = ltree.words[tree_code_word(sorted, uint(a))], cb = ltree.words[tree_code_word(sorted, uint(b))];
    if (ca == cb)
        return 32 + 31 - findMSB(uint(a) ^ uint(b));
    return 31 - findMSB(ca ^ cb);
}

// how many emitters light (tree_dark's left out): the sorted codes' first TREE_NONE (the padding's and the dark
// emitters' code, above every real one)
uint tree_lit(uint sorted)
{
    uint low = 0u, high = tree_count();
    while (low < high)
    {
        uint middle = (low + high) >> 1;
        if (ltree.words[tree_code_word(sorted, middle)] != TREE_NONE)
            low = middle + 1u;
        else
            high = middle;
    }
    return low;
}

void tree_build(uint index)
{
    uint sorted = tree_half();
    int n = int(tree_lit(sorted)), i = int(index);
    if (i == 0)
    {
        ltree.words[0] = uint(n);
        ltree.words[1] = n > 1 ? uint(n) : 0u;
        ltree.words[2] = sorted;
        ltree.words[3] = tree_padded();
        ltree.words[4] = tree_list();
    }
    if (n <= 1)
    {
        if (n == 1)
            ltree.words[tree_node(0u) + 14u] = TREE_NONE;
        return;
    }
    if (i >= n - 1)
        return;
    // (the range's direction and its other end)
    int d = tree_delta(i, i + 1, n, sorted) - tree_delta(i, i - 1, n, sorted) >= 0 ? 1 : -1;
    int least = tree_delta(i, i - d, n, sorted), most = 2;
    while (tree_delta(i, i + most * d, n, sorted) > least)
        most *= 2;
    int l = 0;
    for (int t = most / 2; t >= 1; t /= 2)
    {
        if (tree_delta(i, i + (l + t) * d, n, sorted) > least)
            l += t;
    }
    int j = i + l * d, prefix = tree_delta(i, j, n, sorted);
    // (the split: where the prefix ends)
    int s = 0;
    for (int divide = 2; ; divide *= 2)
    {
        int t = (l + divide - 1) / divide;
        if (tree_delta(i, i + (s + t) * d, n, sorted) > prefix)
            s += t;
        if (t <= 1)
            break;
    }
    int gamma = i + s * d + min(d, 0);
    uint left = min(i, j) == gamma ? uint(gamma) : uint(n + gamma);
    uint right = max(i, j) == gamma + 1 ? uint(gamma + 1) : uint(n + gamma + 1);
    uint at = tree_node(uint(n + i));
    ltree.words[at + 12u] = left;
    ltree.words[at + 13u] = right;
    ltree.words[at + 15u] = 0u;
    ltree.words[tree_node(left) + 14u] = uint(n + i);
    ltree.words[tree_node(right) + 14u] = uint(n + i);
    if (i == 0)
        ltree.words[at + 14u] = TREE_NONE;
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

// TREE_MATERIALS' item: the list's material range r (after the entries: material, first, count)
void tree_material(uint r)
{
    uint list = tree_list(), ranges = list + 8u + tree_count() * TREE_EMITTER_WORDS;
    if (r >= table.words[list + 7u])
        return;
    uint material = table.words[ranges + r * 3u], first = table.words[ranges + r * 3u + 1u],
        count = table.words[ranges + r * 3u + 2u];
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
        Material m = tree_emitter_emission(first + k, twice, normal);
        given += twice * intensity;
        emitted += m.known ? twice * luminance_of(m.emission) : 0.0;
    }
    tree_set(tree_material_slot(material), emitted > 0.0 ? given / emitted : 0.0);
}

void tree_leaf(uint i)
{
    if (i >= ltree.words[0])
        return;
    uint emitter = ltree.words[tree_code_word(ltree.words[2], i) + 1u];
    // (the map from the list's emitters to their leaves: the cosine ray's candidates, tree_cosine_candidate)
    ltree.words[tree_leaf_slot(tree_padded(), tree_count(), emitter)] = i;
    uint material = table.words[tree_list() + 8u + emitter * TREE_EMITTER_WORDS + 11u];
    vec3 a = tree_corner(emitter, 0), b = tree_corner(emitter, 1), c = tree_corner(emitter, 2);
    float twice;
    vec3 normal;
    Material m = tree_emitter_emission(emitter, twice, normal);
    // (its shader's: sum A lum(I) / sum A lum(E) over its surface, TREE_MATERIALS')
    float intensity = tree_float(tree_material_slot(material));
    // (its power: pi x area x its radiance's mean over the triangle, never 0 for a triangle that can emit: the
    // evaluation's combiners are not linear, so a point can glow where the triangle's mean is dark, and a leaf the
    // tree never draws would lose that light; the floor keeps its chance above 0, the estimator unbiased)
    float power = m.known && intensity > 0.0 ?
        max(TREE_PI * 0.5 * twice * luminance_of(m.emission) * intensity, 1.0e-6 * twice) : 0.0;
    uint at = tree_node(i);
    tree_set3(at, min(a, min(b, c)));
    tree_set(at + 3u, power);
    tree_set3(at + 4u, max(a, max(b, c)));
    tree_set(at + 7u, 0.0);
    tree_set3(at + 8u, normal);
    tree_set(at + 11u, 0.5 * TREE_PI);
    ltree.words[at + 12u] = emitter;
    ltree.words[at + 13u] = TREE_NONE;
    // (a leaf's word 15, which only an internal node's refit uses: its shader's intensity over its pattern's mean; a
    // glow's, whose intensity is 1, its emission for the samples (tree_glow_pack, tree_light))
    if (tree_entry_glow(tree_list() + 8u + emitter * TREE_EMITTER_WORDS))
        ltree.words[at + 15u] = tree_glow_pack(m.known ? m.emission : vec3(0.0));
    else
        tree_set(at + 15u, intensity);
}

// the union of two orientation cones (axis, theta_o, theta_e): Conty Estevez and Kulla 2018's appendix
void tree_cone_union(inout vec3 axis, inout float o, inout float e, vec3 axis2, float o2, float e2)
{
    e = max(e, e2);
    if (o2 > o)
    {
        vec3 swap_axis = axis;
        float swap_o = o;
        axis = axis2;
        o = o2;
        axis2 = swap_axis;
        o2 = swap_o;
    }
    float between = acos(clamp(dot(axis, axis2), -1.0, 1.0));
    if (min(between + o2, TREE_PI) <= o)
        return;
    float wide = 0.5 * (o + between + o2);
    if (wide >= TREE_PI)
    {
        o = TREE_PI;
        return;
    }
    // (the axis turned toward the other's by the widening, about their common normal; opposite axes any
    // perpendicular)
    vec3 about = cross(axis, axis2);
    if (dot(about, about) < 1.0e-12)
    {
        vec3 t = abs(axis.x) < 0.9 ? vec3(1.0, 0.0, 0.0) : vec3(0.0, 1.0, 0.0);
        about = cross(axis, t);
    }
    about = normalize(about);
    float turn = wide - o;
    axis = normalize(axis * cos(turn) + cross(about, axis) * sin(turn) + about * dot(about, axis) * (1.0 - cos(turn)));
    o = wide;
}

void tree_refit(uint i)
{
    if (i >= ltree.words[0])
        return;
    uint stamp = floatBitsToUint(pass.indirect[2].x), node = ltree.words[tree_node(i) + 14u];
    while (node != TREE_NONE)
    {
        memoryBarrierBuffer();
        uint at = tree_node(node);
        // (the first child here stops; the second makes the node)
        if (atomicExchange(ltree.words[at + 15u], stamp) != stamp)
            return;
        memoryBarrierBuffer();
        uint l = tree_node(ltree.words[at + 12u]), r = tree_node(ltree.words[at + 13u]);
        vec3 axis = tree_vec3(l + 8u);
        float o = tree_float(l + 7u), e = tree_float(l + 11u);
        float pl = tree_float(l + 3u), pr = tree_float(r + 3u);
        // (a child with no power adds nothing to the cone)
        if (pl <= 0.0 && pr > 0.0)
        {
            axis = tree_vec3(r + 8u);
            o = tree_float(r + 7u);
            e = tree_float(r + 11u);
        }
        else if (pr > 0.0)
            tree_cone_union(axis, o, e, tree_vec3(r + 8u), tree_float(r + 7u), tree_float(r + 11u));
        tree_set3(at, min(tree_vec3(l), tree_vec3(r)));
        tree_set(at + 3u, pl + pr);
        tree_set3(at + 4u, max(tree_vec3(l + 4u), tree_vec3(r + 4u)));
        tree_set(at + 7u, o);
        tree_set3(at + 8u, axis);
        tree_set(at + 11u, e);
        node = ltree.words[at + 14u];
    }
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

// TREE_GUIDE's item i: leaf i the guide's first leaf for the buckets whose start of the total its step holds (each
// bucket's by the same rounding on both sides of a boundary: every bucket once)
void tree_guide(uint i)
{
    uint n = ltree.words[0], padded = tree_padded();
    if (i >= n || n < 2u)
        return;
    uint base = tree_sums_base(padded, tree_count()), sums = base + tree_sums_half(padded) * padded;
    float total = tree_float(sums + n - 1u);
    if (!(total > 0.0))
        return;
    float scale = float(padded) / total;
    uint first = i > 0u ? uint(ceil(tree_float(sums + i - 1u) * scale)) : 0u;
    uint end = i == n - 1u ? padded : min(uint(ceil(tree_float(sums + i) * scale)), padded);
    for (uint j = first; j < end; j++)
        ltree.words[base + 2u * padded + j] = i;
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
    if (mode == TREE_CODES)
    {
        if (i < tree_padded())
            tree_codes(i);
    }
    else if (mode == TREE_SORT)
    {
        if (i < tree_padded())
            tree_sort(i);
    }
    else if (mode == TREE_BUILD)
        tree_build(i);
    else if (mode == TREE_LEAVES)
        tree_leaf(i);
    else if (mode == TREE_REFIT)
        tree_refit(i);
    else if (mode == TREE_MATERIALS)
        tree_material(i);
    else if (mode == TREE_RAYS)
        tree_rays(i);
    else if (mode == TREE_SCAN)
    {
        if (i < tree_padded())
            tree_scan(i);
    }
    else if (mode == TREE_GUIDE)
        tree_guide(i);
}
#endif
