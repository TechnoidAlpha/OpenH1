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
