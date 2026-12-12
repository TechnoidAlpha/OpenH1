// A native 8x8 workgroup shares current-frame radiance only within compatible static surfaces.
// Packed source indices feed a dense indirect ray dispatch across workgroups.
shared uint native_count;
shared uint native_base;
shared uvec4 native_surface[64]; // BSP triangle, shaded and face normals, material
shared vec4 native_point[64]; // camera-relative position and material roughness
shared vec4 native_specular[64]; // head-on reflectance and peak grazing reflectance


void pt_native_select(ivec2 pixel, bool valid_pixel)
{
    uint lane = gl_LocalInvocationIndex;
    ivec2 local = ivec2(gl_LocalInvocationID.xy);
    uint queue_slot = 0u;
    bool present = false;
    native_surface[lane].x = 0xffffffffu;
    if (lane == 0u)
        native_count = 0u;
    if (valid_pixel)
    {
        uvec4 words = lt2_fetch_uint(LT2_IMAGE_INPUTS, pixel);
        present = (words.y & LT2_INPUT_PRESENT) != 0u;
        if (present && words.w == 0u)
        {
            Lt2Vis hit = lt2_vis_read(pixel);
            if (hit.kind == LT2_VIS_KIND_STRUCTURE)
            {
                uvec4 guide = lt2_fetch_uint(LT2_IMAGE_GUIDES, pixel);
                uint material = lt2_surface_material(guide.z, hit);
                vec3 f0, f90;
                lt2_pt_guide_reflectance(material, guide, lt2_fetch(LT2_IMAGE_SPECULAR_ALBEDO, pixel), f0, f90);
                pt_cube_tint(material, f0, f90);
                float gloss = max(f90.r, max(f90.g, f90.b));
                float roughness = pt_roughness(material, float((guide.z >> 16u) & 255u) / 255.0, (guide.z & 0xc000u) == 0xc000u);
                if (!(gloss > 0.0 && roughness < 0.08))
                {
                    native_surface[lane] = uvec4(hit.triangle, guide.x, words.x, material);
                    native_point[lane] = vec4(lt2_pixel_ray(pixel, 0u) * uintBitsToFloat(words.z), roughness);
                    native_specular[lane] = vec4(f0, gloss);
                }
            }
        }
    }
    barrier();
    uint donor = lane;
    uvec4 surface = native_surface[lane];
    if (surface.x != 0xffffffffu)
    {
        uint density = own.seed.w >> 2u;
        uint width = min(density, 4u), height = density == 8u ? 4u : 2u;
        uint x = uint(local.x), y = uint(local.y);
        uint base = (y & ~(height - 1u)) * 8u + (x & ~(width - 1u));
        // Rotate each tile's sampled texel over successive frames, preserving near-native
        // coverage under motion. The other members still use their own G-buffer every frame.
        uint phase = own.seed.x + pcg4d(uvec4(gl_WorkGroupID.xy, base, 0u)).x;
        uint candidate = base + (phase & (width - 1u)) + (((phase / width) & (height - 1u)) * 8u);
        uvec4 other = native_surface[candidate];
        if (candidate != lane && surface.x == other.x && surface.w == other.w)
        {
            vec4 params = native_specular[lane], ref = native_specular[candidate];
            vec4 point = native_point[lane], anchor = native_point[candidate];
            float angle = params.w > 0.01 ? 1.0 - 0.05 * point.w * point.w : 0.97;
            if (abs(point.w - anchor.w) < 0.02 &&
                dot(lt2_unfold(unpackSnorm2x16(surface.y)), lt2_unfold(unpackSnorm2x16(other.y))) >= angle &&
                abs(dot(point.xyz - anchor.xyz, lt2_unfold(unpackSnorm2x16(surface.z)))) <= 0.002 + 0.0005 * length(point.xyz) &&
                all(lessThanEqual(abs(params - ref), 0.015 + 0.15 * min(params, ref))))
                donor = candidate;
        }
    }
    bool fresh = present && donor == lane;
    if (fresh)
        queue_slot = atomicAdd(native_count, 1u);
    barrier();
    if (lane == 0u)
    {
        if (all(equal(gl_WorkGroupID.xy, uvec2(0))))
        {
            NATIVE_LIST[0] = 256u;
            NATIVE_LIST[2] = 1u;
        }
        if (native_count > 0u)
        {
            native_base = atomicAdd(NATIVE_LIST[3], native_count);
            atomicMax(NATIVE_LIST[1], (native_base + native_count + 16383u) / 16384u);
        }
    }
    barrier();
    if (!valid_pixel)
        return;
    uint index = uint(pixel.y * pass.size.x + pixel.x);
    ivec2 source = pixel - local + ivec2(int(donor & 7u), int(donor >> 3u));
    NATIVE_LIST[4u + index] = !present ? 0xffffffffu : uint(source.y * pass.size.x + source.x);
    if (fresh)
        NATIVE_LIST[4u + uint(pass.size.x * pass.size.y) + native_base + queue_slot] = index;
}
