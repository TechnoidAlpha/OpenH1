// LT2_MOVERS_OCCLUSION.GLSL
//
// lt2, lane G: the share of a point's cosine-weighted hemisphere one of the objects' shapes blocks, 0 to 1: the light
// that comes from every side (the sky's, the bounce's) that an object leaves. Copied from the world AO's CPU reference
// (port/linux/game/world_proxies.c's sphere_occlusion, capsule_occlusion, box_occlusion, which its shaders follow
// line for line: docs/world-ao.md, "Proxies' occlusion"), not included from it. Exact, analytic, no rays.

#ifndef LT2_MOVERS_OCCLUSION_GLSL
#define LT2_MOVERS_OCCLUSION_GLSL

#define LT2_OCCLUSION_PI 3.14159265358979
// (a box past this many half diagonals: its faces as patches at their centres)
#define LT2_OCCLUSION_FAR 6.0

// a sphere's (Lagarde and de Rousiers' form, as Quilez gives it, with the horizon's clipping)
float lt2_sphere_occlusion(vec3 centre, float radius, vec3 p, vec3 n)
{
    vec3 d = centre - p;
    float length_squared = dot(d, d);
    if (length_squared <= radius * radius)
        return 1.0;
    float l = sqrt(length_squared), nl = dot(n, d) / l;
    float h2 = length_squared / (radius * radius), k2 = 1.0 - h2 * nl * nl;
    if (k2 > 0.001)
    {
        float cosine = clamp(-nl * sqrt((h2 - 1.0) / max(1.0 - nl * nl, 1.0e-8)), -1.0, 1.0);
        float occlusion = (nl * acos(cosine) - sqrt(k2 * (h2 - 1.0))) / h2 + atan(sqrt(k2 / (h2 - 1.0)));
        return clamp(occlusion / LT2_OCCLUSION_PI, 0.0, 1.0);
    }
    return nl > 0.0 ? nl / h2 : 0.0;
}

// a capsule's (segment a to b, radius r): its tube as a line 2r wide above the tangent plane in closed form, plus its
// caps' spheres by how much of each shows past the tube, never less than the sphere at the segment's nearest point
float lt2_capsule_occlusion(vec3 a, vec3 b, float radius, vec3 p, vec3 n)
{
    vec3 axis = b - a;
    float len = length(axis);
    if (len < 1.0e-4)
        return lt2_sphere_occlusion(a, radius, p, n);
    axis /= len;
    vec3 q = a - p;
    float s0 = -dot(q, axis);
    vec3 w = q + s0 * axis;
    float h = length(w), nw = dot(n, w), nu = dot(n, axis), t0 = -s0, t1 = len - s0, line = 0.0;
    if (abs(nu) < 1.0e-6)
    {
        if (nw <= 0.0)
            t1 = t0;
    }
    else
    {
        float t_horizon = -nw / nu;
        if (nu > 0.0)
            t0 = max(t0, t_horizon);
        else
            t1 = min(t1, t_horizon);
    }
    if (t1 > t0 && h > 1.0e-4)
    {
        float h2 = h * h;
        float f0 = nw * (t0 / (2.0 * h2 * (h2 + t0 * t0)) + atan(t0 / h) / (2.0 * h2 * h)) -
            nu / (2.0 * (h2 + t0 * t0));
        float f1 = nw * (t1 / (2.0 * h2 * (h2 + t1 * t1)) + atan(t1 / h) / (2.0 * h2 * h)) -
            nu / (2.0 * (h2 + t1 * t1));
        line = 2.0 * radius * h / LT2_OCCLUSION_PI * (f1 - f0);
    }
    vec3 to_a = p - a, to_b = p - b;
    float la = length(to_a), lb = length(to_b);
    float weight_a = la > 0.0 ? 0.5 * (1.0 - dot(axis, to_a) / la) : 0.5;
    float weight_b = lb > 0.0 ? 0.5 * (1.0 + dot(axis, to_b) / lb) : 0.5;
    float occlusion = line + weight_a * lt2_sphere_occlusion(a, radius, p, n) +
        weight_b * lt2_sphere_occlusion(b, radius, p, n);
    vec3 closest = a + clamp(s0, 0.0, len) * axis;
    return clamp(max(occlusion, lt2_sphere_occlusion(closest, radius, p, n)), 0.0, 1.0);
}

// an edge's term of a polygon's form factor at p (normal n): the angle it subtends times n . its plane's unit normal
float lt2_box_edge(vec3 n, vec3 a, vec3 b)
{
    vec3 edge_normal = cross(a, b);
    float sine_squared = dot(edge_normal, edge_normal);
    if (!(sine_squared > 1.0e-14 * dot(a, a) * dot(b, b)))
        return 0.0;
    float sine = sqrt(sine_squared);
    return atan(sine, dot(a, b)) * dot(n, edge_normal) / sine;
}

// a box's (centre, unit axes, half extents): the faces turned towards p, each clipped by p's tangent plane, their form
// factor (Lambert's: 1 / 2 pi the sum over the outline's edges); far from it, each front face as a patch
float lt2_box_occlusion(vec3 centre, mat3 axes, vec3 extents, vec3 p, vec3 n)
{
    vec3 offset = p - centre;
    vec3 local = transpose(axes) * offset, local_normal = transpose(axes) * n;
    if (all(lessThanEqual(abs(local), extents)))
        return 1.0;
    float occlusion = 0.0;
    if (dot(offset, offset) >= LT2_OCCLUSION_FAR * LT2_OCCLUSION_FAR * dot(extents, extents))
    {
        for (int axis = 0; axis < 3; axis++)
        {
            int u = (axis + 1) % 3, v = (axis + 2) % 3;
            for (int side = -1; side <= 1; side += 2)
            {
                float out_of = float(side) * local[axis] - extents[axis];
                if (out_of <= 0.0)
                    continue;
                vec3 r;
                r[axis] = float(side) * extents[axis] - local[axis];
                r[u] = -local[u];
                r[v] = -local[v];
                float r2 = dot(r, r), facing = dot(local_normal, r);
                if (facing > 0.0)
                    occlusion += 4.0 * extents[u] * extents[v] * out_of * facing / (LT2_OCCLUSION_PI * r2 * r2);
            }
        }
        return clamp(occlusion, 0.0, 1.0);
    }
    for (int axis = 0; axis < 3; axis++)
    {
        for (int side = -1; side <= 1; side += 2)
        {
            if (float(side) * local[axis] <= extents[axis])
                continue;
            int u = (axis + 1) % 3, v = (axis + 2) % 3;
            vec3 corners[4];
            float heights[4];
            for (int corner = 0; corner < 4; corner++)
            {
                float su = (corner == 1 || corner == 2) ? 1.0 : -1.0, sv = corner >= 2 ? 1.0 : -1.0;
                vec3 c;
                c[axis] = float(side) * extents[axis] - local[axis];
                c[u] = su * extents[u] - local[u];
                c[v] = sv * extents[v] - local[v];
                corners[corner] = c;
                heights[corner] = dot(local_normal, c);
            }
            vec3 exit_point = vec3(0.0), entry_point = vec3(0.0);
            float face = 0.0;
            bool crossed = false;
            for (int corner = 0; corner < 4; corner++)
            {
                int next = (corner + 1) % 4;
                int across = corner == 0 || corner == 2 ? v : u;
                float across_side = corner == 0 || corner == 3 ? -1.0 : 1.0;
                bool above = heights[corner] >= 0.0, next_above = heights[next] >= 0.0;
                float denominator = heights[corner] - heights[next];
                float t = abs(denominator) > 1.0e-20 ? heights[corner] / denominator : 0.0;
                vec3 crossing = corners[corner] + t * (corners[next] - corners[corner]);
                if (above && !next_above)
                {
                    exit_point = crossing;
                    crossed = true;
                }
                if (!above && next_above)
                    entry_point = crossing;
                if ((above || next_above) && across_side * local[across] <= extents[across])
                    face += lt2_box_edge(local_normal, above ? corners[corner] : crossing,
                        next_above ? corners[next] : crossing);
            }
            if (crossed)
                face += lt2_box_edge(local_normal, exit_point, entry_point);
            occlusion += float(side) * face;
        }
    }
    return clamp(abs(occlusion) / (2.0 * LT2_OCCLUSION_PI), 0.0, 1.0);
}

#endif
