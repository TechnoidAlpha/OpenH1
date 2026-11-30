// Halo's fog as a participating medium lit by the pass's light (the volumetric fog: lt/indirect.glsl's GRID_COPY
// integrates it over the light grid's cells, lt/compose.frag applies it to the surfaces the material pass drew).
//
// The medium is the one Halo's own fog data describes, read exactly, with no knob of ours:
// - the data: each window's fog (render.c's render_fog: the sky tag's atmospheric fog, its colour, maximum density
//   D_a, start s and opaque distance o; the camera's cluster's planar fog from the BSP's fog palette, its plane, colour,
//   maximum density D_p, maximum distance Z and maximum depth H), as rasterizer_xbox.c's window fog constants and
//   the fog pass's combiner constants hand it to the backend (xgpu_vulkan_lt_indirect.c's xgpu_vulkan_lt_fog_given).
// - what Halo draws with it (rasterizer_xbox_environment_fog.c's fog pass, its combiners decoded): a seen point's
//   colour c becomes c (1 - f_a) (1 - f_p) + the fogs' colours, where f_a = D_a ramp((z - s) / (o - s)) (z the
//   point's distance along the view's axis; ramp the atmospheric fog density bitmap, 16 texels k / 15, bilinear and
//   clamped: fog_ramp) and f_p = D_p g(z / Z) (e + (1 - e) g(h / H)) (h the point's depth under the fog plane, e the
//   camera's own over H, clamped to [0, 1]; g the planar fog density bitmap's 16 texels, fog_planar_ramp).
// - read as a medium: (1 - f_a)(1 - f_p) is the transmittance T from the eye to the point, so the optical depth is
//   tau = -ln(1 - f_a) - ln(1 - f_p) (the two media's depths add) and the extinction sigma_t = d tau / dz, per world
//   unit (a world unit is 10 feet). Each fog's colour (linear: its 8 bits decoded by 2.2, as the material pass decodes
//   a surface's albedo) is its single-scattering albedo, sigma_s = colour x sigma_t. With D = 1 tau reaches infinity
//   at Halo's own opaque distance, where it ends the view (render.c's z_far). The medium is camera-relative, as Halo's
//   is (its start distance and the planar fog's eye share are the camera's), so it is defined along view rays only.
// - the phase function is isotropic (1 / 4 pi): neither fog tag has an anisotropy. Isotropic in-scattered radiance is
//   sigma_s times the fluence over 4 pi, and the light grid's e0 (the mean over every normal of a plane's irradiance,
//   in the pass's units: radiance of a white Lambertian surface, E / pi) is fluence / (4 pi), so a step's in-scattered
//   light is colour x e0 x (T before - T after): under a uniform white light of 1 exactly Halo's fog colour blend.
// - not modelled, as Halo's medium is camera-relative: the medium's own shadow toward the lights, and light scattered
//   more than once within it (the light it scatters is the scene's light: the suns', the lamps', the bounce's).

// the fog's twelve numbers (the light grid's view row's texels 2-4, xgpu_vulkan_lt_indirect.c's indirect_grid; the GRID_COPY
// draw's pass.indirect[0..2]): plane (n, d) with n . x = d on the fog plane; atmospheric (s, o, D_a, H); planar
// (Z, D_p, the atmospheric colour, the planar colour: each its 8-bit r, g, b as r 65536 + g 256 + b, exact in a float)
struct Fog
{
    vec4 plane;
    vec4 atmospheric;
    vec4 planar;
};

// (rasterizer data's planar fog density bitmap, 16 texels of its first row: its luminance, of 255)
const float FOG_PLANAR_RAMP[16] = float[16](0.0, 3.0, 11.0, 24.0, 42.0, 64.0, 88.0, 114.0, 141.0, 167.0, 191.0, 213.0,
    231.0, 244.0, 252.0, 255.0);

// the atmospheric fog density bitmap at u (texel k k / 15, sampled bilinear and clamped as the fog pass does)
float fog_ramp(float u)
{
    return clamp(u * 16.0 - 0.5, 0.0, 15.0) / 15.0;
}

// the planar fog density bitmap at u (bilinear between its texels, clamped)
float fog_planar_ramp(float u)
{
    float x = clamp(u * 16.0 - 0.5, 0.0, 15.0);
    int i = int(floor(x)), j = min(i + 1, 15);
    return mix(FOG_PLANAR_RAMP[i], FOG_PLANAR_RAMP[j], x - float(i)) / 255.0;
}

// a fog's colour as an albedo (linear)
vec3 fog_colour(float packed)
{
    uint v = uint(max(packed, 0.0) + 0.5);
    return pow(vec3(float((v >> 16) & 255u), float((v >> 8) & 255u), float(v & 255u)) / 255.0, vec3(2.2));
}

// whether the window has fog
bool fog_present(Fog fog)
{
    return fog.atmospheric.z > 0.0 || fog.planar.y > 0.0;
}

// each medium's coverage (1 - its transmittance) from the eye to the point p, z along the view's axis: (atmospheric,
// planar)
vec2 fog_coverage(Fog fog, vec3 eye, vec3 p, float z)
{
    float range = max(fog.atmospheric.y - fog.atmospheric.x, 1.0e-6), depth = max(fog.atmospheric.w, 1.0e-6);
    float atmospheric = fog.atmospheric.z * fog_ramp((z - fog.atmospheric.x) / range);
    float e = clamp((fog.plane.w - dot(fog.plane.xyz, eye)) / depth, 0.0, 1.0);
    float h = (fog.plane.w - dot(fog.plane.xyz, p)) / depth;
    float planar = fog.planar.y * fog_planar_ramp(z / max(fog.planar.x, 1.0e-6)) * (e + (1.0 - e) * fog_planar_ramp(h));
    return clamp(vec2(atmospheric, planar), 0.0, 1.0);
}

// the transmittance from the eye to p
float fog_transmittance(Fog fog, vec3 eye, vec3 p, float z)
{
    vec2 f = fog_coverage(fog, eye, p, z);
    return (1.0 - f.x) * (1.0 - f.y);
}

// the scattering albedo of the medium between two points along a ray, the coverages at each (each fog's colour by its
// share of the step's optical depth; where a fog's transmittance reaches 0 in the step, that fog's)
vec3 fog_step_albedo(Fog fog, vec2 before, vec2 after)
{
    vec3 atmospheric = fog_colour(fog.planar.z), planar = fog_colour(fog.planar.w);
    bool a_ends = after.x >= 1.0, p_ends = after.y >= 1.0;
    if (a_ends || p_ends)
        return a_ends && p_ends ? 0.5 * (atmospheric + planar) : a_ends ? atmospheric : planar;
    float ta = log(max(1.0 - before.x, 1.0e-30)) - log(1.0 - after.x);
    float tp = log(max(1.0 - before.y, 1.0e-30)) - log(1.0 - after.y);
    float total = ta + tp;
    return abs(total) > 1.0e-12 ? (atmospheric * ta + planar * tp) / total : 0.5 * (atmospheric + planar);
}
