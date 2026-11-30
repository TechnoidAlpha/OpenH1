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
// - TREE_LEAVES (every frame): each leaf's triangle's power from its material's emission (lt/material.glsl's
//   evaluation at the triangle's middle, over the triangle's own footprint: the map's level whose texel covers it, so
//   its mean), pi x area x the emission's luminance (one-sided: a Lambertian emitter's exitance), its box, and its
//   cone (its normal, theta_o 0, theta_e pi / 2);
// - TREE_REFIT (every frame, after the leaves): each leaf climbs to the root, a node made by the second of its
//   children to arrive (a stamp a frame exchanged at the node: the first to arrive stops), its box the children's,
//   its power their sum, its cone their cones' union (Conty Estevez and Kulla's appendix).
// The emitters' list (xgpu_vulkan_rt.c's xgpu_vulkan_rt_emitters, in the hit table at the list's word): 8 words (the
// count, the box's low corner and its size), then 12 words an emitter (its corners in the world, its mesh, its
// triangle, its material). The tree's words: TREE_HEADER (the count N, the root, the codes' sorted half, the padded
// count P), the codes' two halves (P pairs: code, emitter), then 2N - 1 nodes of 16 words (0-2 the box's low corner,
// 3 the power, 4-6 its high corner, 7 theta_o, 8-10 the cone's axis, 11 theta_e, 12 the left child (a leaf: its
// emitter), 13 the right (a leaf: TREE_NONE), 14 the parent (the root: TREE_NONE), 15 the refit's stamp): the leaves
// 0 to N - 1 in the codes' order, the internal nodes N to 2N - 2, the root N (a single leaf: 0).

layout(set = 4, binding = 3, std430) coherent buffer LightTree
{
    uint words[];
} ltree;

#define TREE_CODES 0
#define TREE_SORT 1
#define TREE_BUILD 2
#define TREE_LEAVES 3
#define TREE_REFIT 4
#define TREE_HEADER 64u
#define TREE_NONE 0xFFFFFFFFu
#define TREE_NODE_WORDS 16u
#define TREE_PI 3.14159265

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
    uint at = tree_list() + 8u + emitter * 12u + uint(k) * 3u;
    return vec3(uintBitsToFloat(table.words[at]), uintBitsToFloat(table.words[at + 1u]),
        uintBitsToFloat(table.words[at + 2u]));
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

void tree_codes(uint i)
{
    uint n = tree_count(), at = tree_code_word(0u, i);
    if (i >= n)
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

void tree_build(uint index)
{
    int n = int(tree_count()), i = int(index);
    uint sorted = tree_half();
    if (i == 0)
    {
        ltree.words[0] = uint(n);
        ltree.words[1] = n > 1 ? uint(n) : 0u;
        ltree.words[2] = sorted;
        ltree.words[3] = tree_padded();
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

void tree_leaf(uint i)
{
    uint n = tree_count();
    if (i >= n)
        return;
    uint emitter = ltree.words[tree_code_word(ltree.words[2], i) + 1u];
    uint entry = tree_list() + 8u + emitter * 12u;
    uint mesh = table.words[entry + 9u], primitive = table.words[entry + 10u], material = table.words[entry + 11u];
    vec3 a = tree_corner(emitter, 0), b = tree_corner(emitter, 1), c = tree_corner(emitter, 2);
    // (its corners' coordinates and normals, the mesh's attributes)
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
    float twice = length(cross_ab);
    vec3 normal = twice > 0.0 ? cross_ab / twice : vec3(0.0, 0.0, 1.0);
    // (the side it lights: its vertices' normals', the side its shader draws)
    if (dot(normal, vertex_normal) < 0.0)
        normal = -normal;
    vec3 t, bt;
    float sz = normal.z >= 0.0 ? 1.0 : -1.0, fa = -1.0 / (sz + normal.z), fc = normal.x * normal.y * fa;
    t = vec3(1.0 + sz * normal.x * normal.x * fa, sz * fc, -sz * normal.x);
    bt = vec3(fc, sz + normal.y * normal.y * fa, -normal.y);
    // (its emission over the triangle: the maps' level whose texel covers it, the triangle's own coordinates' extent)
    Material m = material_environment(material, (uv[0] + uv[1] + uv[2]) / 3.0, uv[1] - uv[0], uv[2] - uv[0],
        mat3(t, bt, normal), -normal, pass.owners.y);
    float power = m.known ? TREE_PI * 0.5 * twice * luminance_of(m.emission) : 0.0;
    uint at = tree_node(i);
    tree_set3(at, min(a, min(b, c)));
    tree_set(at + 3u, power);
    tree_set3(at + 4u, max(a, max(b, c)));
    tree_set(at + 7u, 0.0);
    tree_set3(at + 8u, normal);
    tree_set(at + 11u, 0.5 * TREE_PI);
    ltree.words[at + 12u] = emitter;
    ltree.words[at + 13u] = TREE_NONE;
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
    uint n = tree_count();
    if (i >= n)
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
}
