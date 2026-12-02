// The light store's samples (STORE's draws, the kernel LT_PART_STORE): lt/store.glsl says what they are

#ifdef LT_PART_STORE
// a lattice point's hat support's sub-triangles within its triangle (the up to six about (i, j)): the k-th one's other
// two corners as steps from it, false where it lies outside the triangle (i + j <= R)
bool store_wedge(int k, int i, int j, int r, out ivec2 a, out ivec2 b)
{
    bool inner = i + j <= r - 1;
    if (k == 0)
    {
        a = ivec2(1, 0);
        b = ivec2(0, 1);
        return inner;
    }
    if (k == 1)
    {
        a = ivec2(-1, 0);
        b = ivec2(-1, 1);
        return i >= 1;
    }
    if (k == 2)
    {
        a = ivec2(0, -1);
        b = ivec2(1, -1);
        return j >= 1;
    }
    if (k == 3)
    {
        a = ivec2(0, -1);
        b = ivec2(-1, 0);
        return i >= 1 && j >= 1;
    }
    if (k == 4)
    {
        a = ivec2(-1, 1);
        b = ivec2(0, 1);
        return i >= 1 && inner;
    }
    a = ivec2(1, -1);
    b = ivec2(1, 0);
    return j >= 1 && inner;
}

// STORE's texel of a draw (pass.indirect[3]: x the first texel, y the draw's texels, w its mode)
void store_main(ivec2 texel)
{
    uint texels = table.words[STORE_HEADER + 3u], k = uint(texel.x) + uint(texel.y) * STORE_SIDE;
    uint mode = floatBitsToUint(pass.indirect[3].w);
    if (table.words[STORE_HEADER] == 0u || texels == 0u || k >= floatBitsToUint(pass.indirect[3].y))
        return;
    uint t = (floatBitsToUint(pass.indirect[3].x) + k) % texels;
    if (mode == STORE_CLEAR)
    {
        for (uint q = 0u; q < STORE_TEXEL_QUADS; q++)
            store.texels[STORE_TEXEL_QUADS * t + q] = vec4(0.0);
        return;
    }
    if (mode == STORE_GATHER_CLEAR)
    {
        store.texels[STORE_TEXEL_QUADS * t + 4u] = store.texels[STORE_TEXEL_QUADS * t + 5u] = vec4(0.0);
        return;
    }
    if (mode == STORE_KEEP || mode == STORE_PUT)
    {
        uint from = mode == STORE_KEEP ? 0u : STORE_TEXEL_QUADS * texels, to = mode == STORE_KEEP ?
            STORE_TEXEL_QUADS * texels : 0u;
        for (uint q = 0u; q < STORE_TEXEL_QUADS; q++)
            store.texels[to + STORE_TEXEL_QUADS * t + q] = store.texels[from + STORE_TEXEL_QUADS * t + q];
        return;
    }
    // (the texel's triangle: the last whose first texel is at most t, the table's words in order)
    uint table_at = table.words[STORE_HEADER], mesh = table.words[STORE_HEADER + 1u];
    uint triangles = table.words[STORE_HEADER + 2u], lo = 0u, hi = triangles - 1u;
    while (lo < hi)
    {
        uint mid = (lo + hi + 1u) >> 1;
        if ((table.words[table_at + mid] >> 10) <= t)
            lo = mid;
        else
            hi = mid - 1u;
    }
    uint word = table.words[table_at + lo], r = word & STORE_MOST_R, local = t - (word >> 10);
    if (r == 0u)
        return;
    // (its lattice point: row j of the first index at most local)
    float a2 = float(2u * r + 3u);
    uint j = uint(max(floor(0.5 * (a2 - sqrt(max(a2 * a2 - 8.0 * float(local), 0.0)))), 0.0));
    while (j > 0u && store_index(0u, j, r) > local)
        j--;
    while (j < r && store_index(0u, j + 1u, r) <= local)
        j++;
    uint i = local - store_index(0u, j, r);
    // (its corners: the structure's own positions and vertex normals in the hit table, lt/material.glsl's)
    uint record = mesh << 2, corners = table.words[record], attributes = table.words[record + 1u];
    uint positions = table.words[record + 2u] + (triangles + 1u) / 2u;
    vec3 corner[3], normal[3];
    for (int c = 0; c < 3; c++)
    {
        uint v = table.words[corners + lo * 3u + uint(c)];
        corner[c] = vec3(uintBitsToFloat(table.words[positions + 3u * v]),
            uintBitsToFloat(table.words[positions + 3u * v + 1u]),
            uintBitsToFloat(table.words[positions + 3u * v + 2u]));
        normal[c] = unfold(unpackSnorm2x16(table.words[attributes + 6u * v + 2u]));
    }
    vec4 sums = store.texels[STORE_TEXEL_QUADS * t], more = store.texels[STORE_TEXEL_QUADS * t + 1u];
    // (the texel's own sequence: its samples' count, so each sample is the next of its strata however rarely its
    // turn comes)
    strata_frame = sums.w;
    ivec2 pixel = ivec2(int(t & 0xFFFFu), int(t >> 16));
    uint h = pcg4d(uvec4(t, floatBitsToUint(sums.w), 0x53544f52u, 7u)).x;
    // (the place: one of the hat's sub-triangles about the point, each alike (their areas are), then a point of it by
    // the hat's density there, the point's own barycentric weight l: over a triangle its marginal is l (1 - l) 6,
    // Beta(2, 2), the median of three uniform draws; the rest uniform along l's level line)
    int wedges = 0;
    ivec2 a, b;
    for (int w = 0; w < 6; w++)
        wedges += store_wedge(w, int(i), int(j), int(r), a, b) ? 1 : 0;
    int pick = min(int(random(h) * float(wedges)), wedges - 1);
    for (int w = 0; w < 6; w++)
        if (store_wedge(w, int(i), int(j), int(r), a, b) && pick-- == 0)
            break;
    float u0 = random(h), u1 = random(h), u2 = random(h), s = random(h);
    float l = max(min(u0, u1), min(max(u0, u1), u2));
    vec2 q = (vec2(float(i), float(j)) + (1.0 - l) * (s * vec2(a) + (1.0 - s) * vec2(b))) / float(r);
    vec3 bw = vec3(1.0 - q.x - q.y, q.x, q.y);
    vec3 p = bw.x * corner[0] + bw.y * corner[1] + bw.z * corner[2];
    vec3 shaded = normalize(bw.x * normal[0] + bw.y * normal[1] + bw.z * normal[2]);
    vec3 flat_n = cross(corner[1] - corner[0], corner[2] - corner[0]);
    flat_n = dot(flat_n, flat_n) > 0.0 ? normalize(flat_n) : shaded;
    if (dot(flat_n, shaded) < 0.0)
        flat_n = -flat_n;
    // (the shadow terminator's offset: p projected onto each corner's tangent plane where it lies below it, blended by
    // the barycentrics, Hanika 2021)
    vec3 lifted = vec3(0.0);
    for (int c = 0; c < 3; c++)
    {
        vec3 to = p - corner[c];
        to -= min(dot(to, normal[c]), 0.0) * normal[c];
        lifted += bw[c] * (corner[c] + to);
    }
    // (the texel's footprint: its sub-triangles' side, the triangle's longest over R)
    float wide = max(max(distance(corner[0], corner[1]), distance(corner[1], corner[2])),
        distance(corner[2], corner[0])) / float(r);
    // (its rays from the surface, no pixel's width under them: ray_lift's floor alone, lt/e1.frag)
    store_lift = 0.004;
    one_mask_keep = RT_MASK_STRUCTURE;
    hit_kinds = HIT_STATIC | HIT_NARROW;
    // (its lights taken at the point, no footprint: pixel_wide, lt/e1.frag)
    Hit here = air_hit(lifted, shaded, 0.0);
    here.owner = 0;
    vec3 dynamic, narrow;
    vec3 value = hit_layers(here, pixel, 0.0, h, dynamic, narrow) + narrow;
    // (the direct layer: the level's light sources' share of that one estimate, and its direction (lt/e1.frag's
    // one_level): unbiased for their light alone, as the one estimate is for the sum)
    vec3 level = one_level, level_d = one_level_d;
    hit_kinds = HIT_ALL;
    // (the gather: one cosine ray about the shaded normal; one under the flat triangle meets that triangle itself. Its
    // light, the gather layer's sample too (lt/store.glsl), the sky's there by the cosine rays' share of it at the
    // interpolated normal (lt/sky.glsl's sky_cosine_share, the balance heuristic against a pixel's own sky sample,
    // lt/e1.frag's sky_direct, which the pixels the layer lights keep): their bounce is lt/indirect.glsl's
    // store_bounce)
    vec3 d = cosine_direction(shaded, stratified(pixel, 3.0));
    bool back = false;
    vec3 gathered = vec3(0.0);
    if (dot(d, flat_n) > 0.0)
    {
        Hit hit = trace(lifted + flat_n * store_lift, d, SUN_REACH, -1, false, RT_MASK_STRUCTURE,
            vec2(wide, lobe_spread(max(dot(d, shaded), 0.0) / 3.14159265, 1.0)));
        if (!hit.hit)
        {
            vec3 sky = real_sky() ? hit.through * sky_light_along(d) : vec3(0.0);
            value += sky;
            gathered = sky * sky_cosine_share(shaded, d);
        }
        else if (hit.stored == -2)
            back = true;
        else if (hit.attributes)
        {
            gathered = store_still_light(hit);
            value += gathered;
        }
    }
    one_mask_keep = 0xFFFFFFFFu;
    store_lift = -1.0;
    strata_frame = -1.0;
    if (any(isnan(value)) || any(isinf(value)) || any(isnan(level)) || any(isinf(level)) || any(isnan(level_d)) ||
        any(isinf(level_d)) || any(isnan(gathered)) || any(isinf(gathered)))
        return;
    float lum = luminance_of(value);
    store.texels[STORE_TEXEL_QUADS * t] = sums + vec4(value, 1.0);
    store.texels[STORE_TEXEL_QUADS * t + 1u] = more + vec4(lum * lum, back ? 1.0 : 0.0, 0.0, 0.0);
    store.texels[STORE_TEXEL_QUADS * t + 2u] += vec4(level, 0.0);
    store.texels[STORE_TEXEL_QUADS * t + 3u] += vec4(level_d, 0.0);
    // (a sample whose gather met the structure's back is a point inside the sealed level: no sample of the open side's
    // bounce, so not counted in the gather layer, whose texel's light is the mean over its support's open part)
    store.texels[STORE_TEXEL_QUADS * t + 4u] += vec4(gathered, back ? 0.0 : 1.0);
    store.texels[STORE_TEXEL_QUADS * t + 5u] += vec4(luminance_of(gathered) * d, 0.0);
}
#endif
