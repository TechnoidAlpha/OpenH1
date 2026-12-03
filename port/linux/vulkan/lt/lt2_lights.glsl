// LT2_LIGHTS.GLSL
//
// lt2, lane D's interface (xgpu_vulkan_lt2.h, docs/lt2.md): the frame's suns and changing lights, and the changing
// lights that can reach a point (its BSP cluster's list, made as the lights change). Read from LT2_IMAGE_LIGHTS (and
// lane D's own slots) only through these functions. Lane D owns it; the others include it read-only.

#ifndef LT2_LIGHTS_GLSL
#define LT2_LIGHTS_GLSL

// one light (xgpu_vulkan_lt2.h's struct xgpu_vulkan_lt2_light)
struct Lt2Light
{
    vec4 position;   // xyz; w the radius (a sun: 0, xyz its unit direction toward it)
    vec4 colour;     // linear rgb power; w the cone's cosine (-1 none)
    vec4 axis;       // a spot's or panel's axis; w the shape (LT2_LIGHT_*)
    vec4 extent;     // the emitter's size (a disk's radius, a panel's halves)
};
#define LT2_LIGHT_POINT 0
#define LT2_LIGHT_SPOT 1
#define LT2_LIGHT_PANEL 2
#define LT2_LIGHT_SUN 3

// the suns this frame
int lt2_sun_count()
{
    return 0;
}

Lt2Light lt2_sun(int index)
{
    return Lt2Light(vec4(0.0, 0.0, 1.0, 0.0), vec4(0.0, 0.0, 0.0, -1.0), vec4(0.0, 0.0, 0.0, float(LT2_LIGHT_SUN)),
        vec4(0.0));
}

// the changing lights that can reach the point p: their first index in the lights' list and their count
uvec2 lt2_lights_at(vec3 p)
{
    return uvec2(0u);
}

// the list's index-th light (an index of lt2_lights_at's range)
Lt2Light lt2_light(uint index)
{
    return Lt2Light(vec4(0.0), vec4(0.0, 0.0, 0.0, -1.0), vec4(0.0), vec4(0.0));
}

#endif
