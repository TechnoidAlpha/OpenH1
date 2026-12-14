// Halo's fog as a participating medium lit by the pass's light (the volumetric fog: the old light pass's GRID_COPY
// integrates it over the light grid's cells, lt/compose.frag applies it to the surfaces the material pass drew).
//
// The medium is the one Halo's own fog data describes, read exactly, with no knob of ours:
// - the data: each window's fog (render.c's render_fog: the sky tag's atmospheric fog, its colour, maximum density
//   D_a, start s and opaque distance o; the camera's cluster's planar fog from the BSP's fog palette, its plane, colour,
//   maximum density D_p, maximum distance Z and maximum depth H), as rasterizer_xbox.c's window fog constants and
//   the fog pass's combiner constants hand it to the backend (the old light pass's xgpu_vulkan_lt_fog_given).
// - what Halo draws with it (rasterizer_xbox_environment_fog.c's fog pass, its combiners decoded): a seen point's
//   colour c becomes c (1 - f_a) (1 - f_p) + A f_a (1 - (1 - e_a) f_p) + P f_p (1 - e_a f_a) (A, P the atmospheric
//   and planar colours, e_a the atmospheric eye share: fog_shares, fog_eye_share), where f_a = D_a ramp((z - s) / (o - s)) (z the
//   point's distance along the view's axis; ramp the atmospheric fog density bitmap, 16 texels k / 15, bilinear and
//   clamped: fog_ramp) and f_p = D_p g(z / Z) (e + (1 - e) g(h / H)) (h the point's depth under the fog plane, e the
//   camera's own over H, clamped to [0, 1]; g the planar fog density bitmap's 16 texels, fog_planar_ramp).
// - read as a medium: (1 - f_a)(1 - f_p) is the transmittance T from the eye to the point, so the optical depth is
//   tau = -ln(1 - f_a) - ln(1 - f_p) (the two media's depths add) and the extinction sigma_t = d tau / dz, per world
//   unit (a world unit is 10 feet). Each fog's colour (linear: its 8 bits decoded by 2.2, as the material pass decodes
//   a surface's albedo) is what open air in the sky's light shows (below). With D = 1 tau reaches infinity
//   at Halo's own opaque distance, where it ends the view (render.c's z_far). The medium is camera-relative, as Halo's
//   is (its start distance and the planar fog's eye share are the camera's), so it is defined along view rays only.
// - the phase function is isotropic (1 / 4 pi): neither fog tag has an anisotropy. Isotropic in-scattered radiance is
//   the scattering coefficient times the fluence over 4 pi, and the light grid's e0 (the mean over every normal of a plane's irradiance,
//   in the pass's units: radiance of a white Lambertian surface, E / pi) is fluence / (4 pi).
// - the colour is a LIT colour, not an albedo: Halo blends to it whatever the light, and the sky tags' fog colours
//   track their own maps' light (a50's night 0.09 luminance, the day maps' 0.64-0.94; c40's 0.2 x its cyan sun's
//   hue). It is the colour of open air in the sky's light. So a step's in-scattered light is the colour x (e0 there /
//   e0_sky) x (T before - T after), e0 there with the bounce left out (fog_cell_light: the same quantity as e0_sky; the
//   tag's lit colour already holds all that open air receives), e0_sky the open-air, unshadowed e0 the sky's own light gives (xgpu_vulkan_lt.c's
//   lt_fog_sky: the suns' rows' power / 4; and the drawn sky's, the sky map's mean radiance, the old light pass's
//   fog_reference; with HALO_LT_SKY_LIGHT=0 the tag's fills' power / 4 and dome's / 2 in its place): relative light. Open sunlit air at full
//   coverage shows exactly the tag's colour, shadowed air and interiors less, lamps add. colour / e0_sky is no
//   albedo: it tops 1 on several maps (b30's blue 1.5, b40 2.1, blood gulch 2.0), as the air is also lit by the
//   visible sky (a blue sky makes blue haze), which the tag's lights leave out; so nothing is clamped. Where the
//   level is not lit live (no e0_sky) e0_sky is 1, the old reading.
// - the blend over the surfaces is linear, as light adds: T linear + S, S each fog's colour by its share of the
//   point's coverage, times the light in the fog over the open air's (lt/compose.frag's fogged). Halo lerps in its
//   framebuffer's gamma, the Xbox's limit, so a fog over a surface darker than it shows more of its light here than
//   Halo's (Blood Gulch's aerial haze). The transparents, blended by the hardware into that gamma framebuffer, keep
//   Halo's lerp, lit so (xgpu_spirv.c's lt_fog_register).
// - not modelled, as Halo's medium is camera-relative: the medium's own shadow toward the lights, and light scattered
//   more than once within it (the light it scatters is the scene's light: the suns', the lamps', the bounce's).

// the fog's twelve numbers (the light grid's view row's texels 2-4, the old light pass's indirect_grid; the GRID_COPY
// draw's pass.indirect[0..2]): plane (n, d) with n . x = d on the fog plane; atmospheric (s, o, D_a, H); planar
// (Z, D_p, the atmospheric colour, the planar colour: each its 8-bit r, g, b as r 65536 + g 256 + b, exact in a float)
struct Fog
{
    vec4 plane;
    vec4 atmospheric;
    vec4 planar;
};

// (rasterizer data's planar fog density bitmap, 16 texels of its first row: its luminance, of 255;
// packed into 4 scalar uints instead of const float[16] so dynamic indexing never spills to per-fiber pvtmem)
float fog_planar_ramp_at(int idx)
{
    uint w = idx < 8
        ? (idx < 4 ? 0x180b0300u : 0x7258402au)
        : (idx < 12 ? 0xd5bfa78du : 0xfffcf4e7u);
    return float((w >> ((idx & 3) * 8)) & 255u);
}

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
    return mix(fog_planar_ramp_at(i), fog_planar_ramp_at(j), x - float(i)) * (1.0 / 255.0);
}

// a fog's colour (linear: its 8 bits decoded by 2.2)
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
    // Halo's sky tags author atmospheric fog coverage for Xbox gamma-space compositing
    // (mix(c_srgb, F_srgb, f)). Applying raw gamma coverage directly in linear light
    // amplifies perceived haze ~1.6x over dark canyon cliffs (e.g. Blood Gulch).
    // Map gamma-authored atmospheric coverage to perceptually matched linear opacity while
    // preserving exact 0 and 1 endpoints (opaque z_far unchanged).
    float atm_gamma = clamp(fog.atmospheric.z * fog_ramp((z - fog.atmospheric.x) / range), 0.0, 1.0);
    float atmospheric = atm_gamma > 0.0 ? pow(atm_gamma, 1.45) : 0.0;
    // Physical boundary-layer scale height for upward sky-bound rays: dense horizon mist thins
    // smoothly with altitude so aircraft flying high against clear sky / Threshold (e.g. b30
    // Pelican) retain contrast instead of washing out to flat milky grey, while keeping ground,
    // ocean, and canyon walls untouched.
    if (atmospheric > 0.0 && p.z > eye.z + 3.0)
    {
        float climb = p.z - eye.z;
        float dist = max(length(p - eye), 1.0e-3);
        float elev = smoothstep(0.035, 0.14, climb / dist);
        atmospheric *= mix(1.0, max(exp(-(climb - 3.0) * 0.085), 0.22), elev);
    }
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

// the atmospheric fog's share in front of the planar fog where both cover a point: Halo's atmospheric eye density
// (rasterizer_xbox_environment_fog.c's _rasterizer_environment_fog_begin: the eye's height above the fog plane over
// the atmospheric fog's maximum distance, clamped to [0, 1]), this frame's; 1 where the fog's atmosphere is dominant
// (dominant: the backend's word from the game's fog pass, the old light pass's fog_dominant)
float fog_eye_share(Fog fog, vec3 eye, float dominant)
{
    if (dominant > 0.5)
        return 1.0;
    return clamp((dot(fog.plane.xyz, eye) - fog.plane.w) / max(fog.atmospheric.y, 1.0e-6), 0.0, 1.0);
}

// each fog's share of a point's coverage 1 - T (coverage f: atmospheric, planar), as Halo's fog pass splits it (its
// combiners, decoded): the atmospheric colour by f_a (1 - (1 - e) f_p), the planar by f_p (1 - e f_a), e the
// atmospheric fog's share in front (fog_eye_share). The two add to 1 - (1 - f_a)(1 - f_p): where the fogs overlap,
// the planar fog's colour is seen through the atmospheric fog's eye share only, so the far water under a low eye
// shows the planar fog's colour, not the air's
vec2 fog_shares(vec2 f, float e)
{
    return vec2(f.x * (1.0 - (1.0 - e) * f.y), f.y * (1.0 - e * f.x));
}

// Halo's fog screen (rasterizer_xbox_environment_fog.c's _rasterizer_environment_fog_screen_begin and _end: drawn
// where the eye is inside the planar fog's depth) as a medium along the view ray, read exactly from its draws. Its
// layers (up to 4 screen-wide noise maps, scrolled by the camera's strafe, zoom and turn and by the wind) blend over
// the window as colour C by their coverage N = 1 - prod (1 - n_i) (n_i a layer's map's r, g, b by its weights, its
// density (1 - |2u - 1|^3)^2 x the eye's density x the far density, the animation's frames: lt/compose.frag's
// fog_screen_noise), N per pixel and in screen space, whatever the depth. Where its near and far densities differ,
// an alpha pre-pass first writes each drawn point's share R(z) = r + (1 - r) g((z - near) / (far - near)) (z the
// point's view distance, r the near density over the far, g the planar fog density bitmap, fog_planar_ramp: its
// combiners decoded, the alpha 1 - R, its blend's 1 - destination alpha R) and the layers add C N R. Read as a
// medium: R(z) is how much of the screen's coverage lies before z, so the coverage from the eye to z is N R(z), the
// transmittance 1 - N R(z) (where the densities are equal no ramp is drawn: R is 1 from the eye on, the layers
// blended over the whole window as a layer at the eye). Its colour is a lit colour as the fog's (relative to the
// sky's light, fog_step_scatter), its in-scattered light N times the ramp's, each step C (e0 there / e0_sky)
// (R after - R before) (the old light pass's grid_fog_screen). It is in front of the fog, as Halo draws it over the
// fogged picture: linear' = (1 - N R)(T linear + S) + N R S_R / R.
// A zero near density is valid: the screen starts clear, then builds up between near and far.
// With no screen the backend supplies four zeros; a constant screen has no ramp and r = 1.
bool fog_screen_present(vec4 screen)
{
    return screen.z > 0.0 || screen.y > screen.x;
}

// the fog screen's share of its coverage before view distance z (screen: near, far, r, the colour)
float fog_screen_ramp(vec4 screen, float z)
{
    if (!fog_screen_present(screen) || z <= 0.0)
        return 0.0;
    float u = (z - screen.x) / max(screen.y - screen.x, 1.0e-6);
    return screen.z + (1.0 - screen.z) * fog_planar_ramp(u);
}

// a cell's light as the fog's colour is relative to it (fog_step_scatter): its e0 less the bounce, the same quantity
// as e0_sky (the lights' direct light by their visibility there, the lamps, the dome where it is open). The cell keeps
// that share's luminance, sky (the old light pass's grid_main); its colour is taken as e0's
vec3 fog_cell_light(vec3 e0, float sky)
{
    float whole = dot(e0, vec3(0.2126, 0.7152, 0.0722));
    return whole > 0.0 ? e0 * clamp(sky / whole, 0.0, 1.0) : vec3(0.0);
}

// the light a step of the medium scatters toward the eye (linear) between two points along a ray, the coverages at
// each, over the light it is lit by, sky (e0_sky, above; 0: 1): each fog's colour by the step's change of its share
// (fog_shares), so under one light the steps add to exactly Halo's fog colour, A s_a + P s_p, and in all to the light
// taken out of the view, T before - T after; times its e0 that is the step's in-scattered light
// (its parts the same along a ray, fog_step_colours: the fogs' colours and the reference, once a ray, not a step)
struct FogStep
{
    vec3 atmospheric, planar, reference;
};

FogStep fog_step_colours(Fog fog, vec3 sky)
{
    FogStep c;
    c.reference = max(sky.r, max(sky.g, sky.b)) > 0.0 ? max(sky, vec3(1.0e-6)) : vec3(1.0);
    c.atmospheric = fog_colour(fog.planar.z);
    c.planar = fog_colour(fog.planar.w);
    return c;
}

vec3 fog_step_scatter_by(FogStep c, vec2 before, vec2 after, float e)
{
    vec2 change = fog_shares(after, e) - fog_shares(before, e);
    return (c.atmospheric * change.x + c.planar * change.y) / c.reference;
}

vec3 fog_step_scatter(Fog fog, vec2 before, vec2 after, float e, vec3 sky)
{
    return fog_step_scatter_by(fog_step_colours(fog, sky), before, after, e);
}
