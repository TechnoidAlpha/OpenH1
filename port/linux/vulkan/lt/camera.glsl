// The light pass's camera (xgpu_stream.h's struct xgpu_world_ao_pass: camera[0] the eye, [1] the ray through the
// window's middle, [2] and [3] its change a unit of the screen's x and y, -1 to 1 over the window's corners) is the
// raster's own: xgpu_vulkan_lt.c's xgpu_vulkan_lt_drawn_camera makes it from the draws' screen conversion, so a
// pixel's ray is the ray its drawn sample was found along (the conversion's half pixel, the jitter, the viewport's
// rounding). Its middle ray is then off the view's axis by the offset (the drawn picture's middle off the window's),
// as an off-centre projection's is: [1] is the axis plus that offset, [2] and [3] at right angles to the axis and to
// each other. A projection of its own (the first-person weapon's: its screen tangents scaled by t, the same eye,
// axis and crop) scales the offset with the tangents.

// the middle ray's part off the view's axis
vec3 camera_offset(vec3 middle, vec3 right, vec3 down)
{
    return right * (dot(middle, right) / dot(right, right)) + down * (dot(middle, down) / dot(down, down));
}

// the view's axis: one unit along it is the image plane's distance
vec3 camera_axis(vec3 middle, vec3 right, vec3 down)
{
    return middle - camera_offset(middle, right, down);
}

// the ray (not made a unit long) through a screen point, its projection's tangents t times the view's
vec3 camera_ray(vec3 middle, vec3 right, vec3 down, vec2 screen, float t)
{
    vec3 offset = camera_offset(middle, right, down);
    return middle - offset + (offset + right * screen.x + down * screen.y) * t;
}

// where the point eye + w is on the screen, and its distance along the axis in the axis's units (along); its
// projection's tangents t times the view's
vec2 camera_screen(vec3 middle, vec3 right, vec3 down, vec3 w, float t, out float along)
{
    vec3 axis = camera_axis(middle, right, down);
    vec2 at = vec2(dot(w, right) / dot(right, right), dot(w, down) / dot(down, down));
    vec2 off = vec2(dot(middle, right) / dot(right, right), dot(middle, down) / dot(down, down));
    along = dot(w, axis) / dot(axis, axis);
    return (at / along - off * t) / t;
}

// the drawn picture's middle off the window's middle, in the window's pixels (x right, y down): the screen point of
// the view's axis, as pixels. Its change from one frame to the next is the jitter's: what the guides' motion leaves out
vec2 camera_drawn(vec3 middle, vec3 right, vec3 down, ivec4 corners)
{
    vec2 off = vec2(dot(middle, right) / dot(right, right), dot(middle, down) / dot(down, down));
    return -off * 0.5 * vec2(corners.zw - corners.xy);
}
