bool inside(ivec2 p, ivec4 rectangle)
{
    return all(greaterThanEqual(p, rectangle.xy)) && all(lessThan(p, rectangle.zw));
}

// Use the same screen convention as the raster and its skinned vertex
// history. Motion omits camera jitter. The camera fallback is for the BSP.
bool previous_pixel(ivec2 p, vec3 point, uint owner, uint motion, out ivec2 previous)
{
    vec4 cam[4] = pass.previous;
    vec2 at;
    if (motion != 0u)
    {
        vec2 delta = unpackSnorm2x16(motion ^ 0x80008000u) * 0.25;
        vec2 uv = (vec2(p - pass.corners.xy) + 0.5 -
            camera_drawn(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, pass.corners)) /
            vec2(pass.corners.zw - pass.corners.xy);
        at = vec2(pass.previous_corners.xy) + (uv - delta) * vec2(pass.previous_corners.zw - pass.previous_corners.xy)
            + camera_drawn(cam[1].xyz, cam[2].xyz, cam[3].xyz, pass.previous_corners);
    }
    else
    {
        if (owner != 0u)
            return false;
        float along;
        vec2 screen = camera_screen(cam[1].xyz, cam[2].xyz, cam[3].xyz, point - cam[0].xyz, 1.0, along);
        if (!(along > 0.0))
            return false;
        at = vec2(pass.previous_corners.xy) + (0.5 * screen + 0.5) * vec2(pass.previous_corners.zw - pass.previous_corners.xy);
    }
    previous = ivec2(floor(at));
    return inside(previous, pass.rectangle) && inside(previous, pass.previous_corners);
}

// Continuous subpixel variant of previous_pixel: returns pixel-center coordinates
// (where integer pixel q has center vec2(q) + 0.5) for bilinear bilateral history fetches.
bool previous_pixel_subpixel(ivec2 p, vec3 point, uint owner, uint motion, out vec2 prev_at)
{
    vec4 cam[4] = pass.previous;
    vec2 at;
    if (motion != 0u)
    {
        vec2 delta = unpackSnorm2x16(motion ^ 0x80008000u) * 0.25;
        vec2 uv = (vec2(p - pass.corners.xy) + 0.5 -
            camera_drawn(pass.camera[1].xyz, pass.camera[2].xyz, pass.camera[3].xyz, pass.corners)) /
            vec2(pass.corners.zw - pass.corners.xy);
        at = vec2(pass.previous_corners.xy) + (uv - delta) * vec2(pass.previous_corners.zw - pass.previous_corners.xy)
            + camera_drawn(cam[1].xyz, cam[2].xyz, cam[3].xyz, pass.previous_corners);
    }
    else
    {
        if (owner != 0u)
            return false;
        float along;
        vec2 screen = camera_screen(cam[1].xyz, cam[2].xyz, cam[3].xyz, point - cam[0].xyz, 1.0, along);
        if (!(along > 0.0))
            return false;
        at = vec2(pass.previous_corners.xy) + (0.5 * screen + 0.5) * vec2(pass.previous_corners.zw - pass.previous_corners.xy);
    }
    prev_at = at;
    return !any(isnan(at)) && !any(isinf(at)) &&
        all(greaterThanEqual(at, vec2(pass.rectangle.xy))) && all(lessThan(at, vec2(pass.rectangle.zw))) &&
        all(greaterThanEqual(at, vec2(pass.previous_corners.xy))) && all(lessThan(at, vec2(pass.previous_corners.zw)));
}

// Previous-frame unit ray through a pixel's center (matching lt2_pixel_ray in lt2_common.glsl).
vec3 lt2_prev_pixel_ray(ivec2 pixel, uint owner)
{
    vec2 low = vec2(pass.previous_corners.xy), size = max(vec2(pass.previous_corners.zw) - low, vec2(1.0));
    vec2 screen = (vec2(pixel) + 0.5 - low) * 2.0 / size - 1.0;
    float t = lt2_first_person(owner) && pass.previous[2].w > 0.0 ? pass.previous[2].w : 1.0;
    return normalize(camera_ray(pass.previous[1].xyz, pass.previous[2].xyz, pass.previous[3].xyz, screen, t));
}
