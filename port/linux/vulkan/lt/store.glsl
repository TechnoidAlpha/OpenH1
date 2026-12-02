// The still world's light store ("the live bake", ~/dev/rt2-live-bake-design.md; xgpu_vulkan_rt.c's
// xgpu_vulkan_rt_store, xgpu_vulkan_lt_indirect.c's indirect_store_frame): the static light on the level's structure
// (its BSP's render mesh), lit by the pass's own tracer as the map loads and refined a little every frame, stored on
// the structure's own triangles. Never Bungie's lightmap texels: only its layout's geometry is read (which triangles
// its makers lit, and how finely: each one's lightmap texel's side).
//
// Where the light lives: each triangle of the structure a lattice of R + 1 points a side (R its subdivisions, its
// longest side over a scale of its lightmap texel's side: xgpu_vulkan_rt.c's xgpu_vulkan_rt_store), its points at
// barycentrics (i / R, j / R), i + j <= R, its corners and edges among them (mesh colours, Yuksel et al. 2010), so the two
// triangles of an edge hold points at the same places
// and the light read across it is continuous to the texels' own error. A point (a texel) holds the mean of its samples
// over its hat function's support (the sub-triangles about it within its triangle, each sample's place drawn with the
// hat's own density): the light reconstructed by linear interpolation over a sub-triangle (store_read) is then the
// texels' basis's own, and no sample sits on the very line where a wall meets the floor.
//
// What a texel holds: the static light's irradiance over pi (the pass's units) at its surface, for the triangle's
// interpolated normal (what a traced hit's normal is: lt/indirect.glsl's trace), the same light the radiance cache's
// static layers hold (lt/indirect_cache.glsl: the level's light sources, the suns and fills, the narrow suns, the
// sky's dome and every bounce of them), the still world's alone: its rays stop at the structure and the scenery that
// never moves (RT_MASK_STRUCTURE), never at an object that may move, and no dynamic light is in it. Kept as sums:
// the light's (r, g, b), the samples' count, the sum of the luminance's squares (the texel's variance), and the
// samples whose gather ray met a back face of the structure (a point outside the level's sealed space: inside a wall).
// And its direct layer: the level's light sources' direct light alone (lt/di.glsl's kind 0, the pixels' level
// reservoirs' light; not the suns, whose rays the pixels keep), its irradiance over pi at the interpolated normal and
// its dominant direction, the sum of each sample's light's luminance times its unit direction toward the light (a
// directional lightmap's: store_direct reads it back exact at the interpolated normal, and for one light at any
// normal). Four vec4s a texel, the live texels first, then the kept half (the workbench's checkpoint: STORE_KEEP,
// STORE_PUT): 0 the light's sums and the count, 1 the luminance's squares and the back faces, 2 the direct layer's
// sums, 3 its direction's.
//
// Its header in the hit table's record of mesh 0 (no mesh has id 0: xgpu_vulkan_rt_mesh_indexed): the triangles'
// table's word (0: no store), the structure's mesh, its triangle count, its texels. The table a word a triangle:
// its first texel << 10 | R (0: none, a triangle with no lightmap layout: never held).
//
// A sample (store_main, STORE_REFINE: one a texel a draw's texel, the texels in turn): its place in the hat's support,
// moved off the flat triangle onto the surface its vertex normals describe (Hanika 2021, "Hacking the shadow
// terminator", Ray Tracing Gems II ch. 4: rays from a coarse smooth-shaded mesh's flat triangles shadow themselves);
// its direct light, one shadow ray for every static light (lt/indirect.glsl's hit_layers, HIT_STATIC and HIT_NARROW,
// the cache's own next-event estimator), and one cosine ray whose hit gives back its albedo times the store's light
// there (the cache's static layers where the store holds none: the scenery, a triangle not yet sampled), the sky's
// where it leaves the scene: a bounce a sample, every bounce as the store converges, the progressive way the cache
// gathers its own. A hit's emission is not added: the level's emitters are the direct light's (the cache's rule).

#define STORE_HEADER 0u
#define STORE_TEXEL_WORDS 16u
#define STORE_TEXEL_QUADS 4u
// the most subdivisions a triangle's side takes (its table word's low 10 bits)
#define STORE_MOST_R 1023u
// the store's draws' width (xgpu_vulkan_lt_indirect.c's INDIRECT_STORE_SIDE)
#define STORE_SIDE 1024u
// the modes of a store draw (pass.indirect[3].w; xgpu_vulkan_lt_indirect.c's INDIRECT_STORE_*)
#define STORE_REFINE 0u
#define STORE_CLEAR 1u
#define STORE_KEEP 2u
#define STORE_PUT 3u

// (the store's words only in the kernels that read it, STORE_TAG, and the direct light's store kernels,
// STORE_DIRECT: with it off, the others are as before it)
#if defined(STORE_TAG) || defined(STORE_DIRECT)
#ifdef LT_PART_STORE
layout(set = 4, binding = 7, std430) restrict buffer LightStore
#else
layout(set = 4, binding = 7, std430) restrict readonly buffer LightStore
#endif
{
    vec4 texels[];
} store;

// a lattice point's index in its triangle's texels (row j's first: j (2R + 3 - j) / 2)
uint store_index(uint i, uint j, uint r)
{
    return j * (2u * r + 3u - j) / 2u + i;
}

// a texel's light (its mean) where it is known and on the level's open side: its samples are some, and at most half
// of them met a back face (a point whose hemisphere is mostly inside the sealed structure is inside it)
bool store_texel(uint at, out vec3 e)
{
    vec4 a = store.texels[STORE_TEXEL_QUADS * at], b = store.texels[STORE_TEXEL_QUADS * at + 1u];
    e = a.w > 0.0 ? a.rgb / a.w : vec3(0.0);
    return a.w > 0.0 && 2.0 * b.y <= a.w;
}

// the three texels about barycentrics bary on a triangle of table word word (its first texel << 10 | R), and their
// linear weights (the sub-triangle's barycentrics: the texels' hat basis); false where the triangle has none
bool store_corners(uint word, vec2 bary, out uint at[3], out vec3 w)
{
    uint r = word & STORE_MOST_R, first = word >> 10;
    at[0] = at[1] = at[2] = 0u;
    w = vec3(0.0);
    if (r == 0u)
        return false;
    vec2 x = bary * float(r);
    ivec2 base = clamp(ivec2(floor(x)), ivec2(0), ivec2(int(r) - 1));
    // (a point past the lattice's last row of sub-triangles, by rounding, in its lower one)
    if (base.x + base.y > int(r) - 1)
        base.x = int(r) - 1 - base.y;
    vec2 f = x - vec2(base);
    bool upper = f.x + f.y > 1.0 && base.x + base.y <= int(r) - 2;
    ivec2 corner[3];
    if (upper)
    {
        corner[0] = base + ivec2(1, 1);
        corner[1] = base + ivec2(1, 0);
        corner[2] = base + ivec2(0, 1);
        w = vec3(f.x + f.y - 1.0, 1.0 - f.y, 1.0 - f.x);
    }
    else
    {
        corner[0] = base;
        corner[1] = base + ivec2(1, 0);
        corner[2] = base + ivec2(0, 1);
        w = vec3(1.0 - f.x - f.y, f.x, f.y);
    }
    w = max(w, vec3(0.0));
    for (int k = 0; k < 3; k++)
        at[k] = first + store_index(uint(corner[k].x), uint(corner[k].y), r);
    return true;
}

// the store's direct layer (the level's light sources' direct light) at barycentrics bary of the structure's triangle
// triangle, for a receiver of interpolated normal n and shaded (bump-mapped) normal shaded: its irradiance over pi E at
// the interpolated normal and its dominant direction D, interpolated over the known texels (store_texel's rule) and
// renormalized, then E dot(shaded, D) / dot(n, D), the directional lightmap's reconstruction ("dominant direction"):
// exact at n itself, and for a single light (D its direction) at every shaded normal, since each of its samples'
// light is its irradiance's cosine at the normal it was taken for. dot(n, D) > 0 wherever the layer holds light: D is a
// positive sum of directions each with a positive cosine to the normal its texel was lit for (the structure's
// interpolated normal, n here). False where the store holds none of the triangle
bool store_direct(uint triangle, vec2 bary, vec3 n, vec3 shaded, out vec3 e)
{
    e = vec3(0.0);
    uint table_at = table.words[STORE_HEADER];
    if (table_at == 0u || triangle >= table.words[STORE_HEADER + 2u])
        return false;
    uint at[3];
    vec3 w;
    if (!store_corners(table.words[table_at + triangle], bary, at, w))
        return false;
    vec3 sum = vec3(0.0), direction = vec3(0.0);
    float weights = 0.0;
    for (int k = 0; k < 3; k++)
    {
        vec3 unused;
        if (w[k] > 0.0 && store_texel(at[k], unused))
        {
            float count = store.texels[STORE_TEXEL_QUADS * at[k]].w;
            sum += w[k] * store.texels[STORE_TEXEL_QUADS * at[k] + 2u].rgb / count;
            direction += w[k] * store.texels[STORE_TEXEL_QUADS * at[k] + 3u].xyz / count;
            weights += w[k];
        }
    }
    if (!(weights > 0.0))
        return false;
    float facing = dot(n, direction);
    e = facing > 0.0 ? sum / weights * (max(dot(shaded, direction), 0.0) / facing) : vec3(0.0);
    return true;
}
#endif

#ifdef STORE_TAG

// the store's light at a traced hit (its irradiance over pi from the static light): the texels of the hit's
// sub-triangle interpolated by its barycentrics, the known ones (store_texel) renormalized; false where the hit is
// none of the store's (another mesh, the structure's back, a triangle with no texels) or none of them is known
bool store_read(Hit hit, out vec3 e)
{
    e = vec3(0.0);
    uint table_at = table.words[STORE_HEADER];
    if (hit.stored < 0 || table_at == 0u)
        return false;
    uint at[3];
    vec3 w;
    if (!store_corners(table.words[table_at + uint(hit.stored)], hit.bary, at, w))
        return false;
    vec3 sum = vec3(0.0);
    float weights = 0.0;
    for (int k = 0; k < 3; k++)
    {
        vec3 t;
        if (w[k] > 0.0 && store_texel(at[k], t))
        {
            sum += w[k] * t;
            weights += w[k];
        }
    }
    if (!(weights > 0.0))
        return false;
    e = sum / weights;
    return true;
}
#endif
