// Forerunner SENV. This branch runs once per source tile at map load.
// The base's alpha carries finish information. Only actual opposing slopes
// or identified panel joints can recess the surface. Base RGB is UNORM sRGB.
float fr_y(vec3 c) { return dot(c, vec3(.25, .625, .125)); }

vec4 fr_read(sampler2D tex, vec2 uv)
{
    return textureLod(tex, uv, 0.);
}

// Positive = both sides of the recess face inward. The Xbox normal is +B.
// Flat printed stripes, labels and color-only weathering give zero depth.
float fr_inward(vec2 p, vec2 d)
{
    vec2 x = vec2(d.x, 0.), y = vec2(0., d.y);
    vec2 a = vec2(fr_read(src_bump,p-x).x, fr_read(src_bump,p-y).y);
    vec2 b = vec2(fr_read(src_bump,p+x).x, fr_read(src_bump,p+y).y);
    vec2 pair = max(min(a - 128./255., 128./255. - b) - .022, 0.);
    return min(1., 6. * length(pair));
}

void fr_bake(ivec2 xy, vec2 uv, CadOp finish)
{
    vec2 size = vec2(textureSize(src_base, 0));
    vec2 texel = 1. / size;
    vec2 p = uv * size - .5;
    vec2 f = fract(p);
    vec2 st = (floor(p) + mix(f, f*f*(3.-2.*f), .43) + .5) * texel;
    vec4 base = fr_read(src_base, st);
    vec2 u = vec2(texel.x, 0.), v = vec2(0., texel.y);
    vec3 near = .25 * (fr_read(src_base,st-u).rgb + fr_read(src_base,st+u).rgb
                     + fr_read(src_base,st-v).rgb + fr_read(src_base,st+v).rgb);
    vec3 broad = .25 * (fr_read(src_base,st-4.*u).rgb + fr_read(src_base,st+4.*u).rgb
                      + fr_read(src_base,st-4.*v).rgb + fr_read(src_base,st+4.*v).rgb);

    float repeatB = finish.b.x;
    float trim = finish.b.y;
    float weather = finish.a.w;
    vec2 slope = vec2(0.);
    float depth = 0., spec = base.a, variance = 0.;
    if (repeatB > 0.)
    {
        // Use the bump lattice for high-repeat cliff and Library copper.
        // Average sub-texel normals before encoding and retain their variance.
        vec2 q = repeatB > 1. ? uv * repeatB : st;
        vec4 b = fr_read(src_bump, q);
        if (repeatB > 1.)
        {
            vec2 dd = vec2(.25 * repeatB) / vec2(pc.dims.xy);
            b = .25 * (fr_read(src_bump,q-dd) + fr_read(src_bump,q+dd)
                     + fr_read(src_bump,q-vec2(dd.x,-dd.y)) + fr_read(src_bump,q+vec2(dd.x,-dd.y)));
        }
        vec3 source = (b.xyz * 255. - 128.) / 127.;
        vec2 sn = source.xy / max(.52, source.z);
        slope = sn * smoothstep(.032,.091,length(sn));
        spec *= b.a;
        depth = max(fr_inward(q, texel * .95), max(.93 * fr_inward(q, texel * 2.),
                    .72 * fr_inward(q, texel * 3.65)));
        if (repeatB > 1.)
        {
            depth *= .22;
            float len = clamp(length(source), .5, 1.);
            variance = (1.-len) / len;
        }
    }
    // The exterior narrow sheet lacks a bump. Only these measured vertical
    // breaks are joints. In particular, keep its painted circuitry planar.
    if (trim == 2.)
    {
        float x = st.x * 512.;
        vec4 d = x - vec4(97., 157., 261., 454.);
        float dx = d.x;
        if (abs(d.y) < abs(dx)) dx = d.y;
        if (abs(d.z) < abs(dx)) dx = d.z;
        if (abs(d.w) < abs(dx)) dx = d.w;
        float flank = smoothstep(.35, 1.55, abs(dx));
        slope.x = -sign(dx) * 1.45 * flank * (1.-flank);
        depth = .83 * (1.-flank);
    }

    float bevel = smoothstep(.07,.42,length(slope));
    float cut = smoothstep(.08,.88,depth);
    // Remove local baked key/rim and cavity contrast in the luminance
    // channel. Clamp the correction and preserve pigment and broad staining.
    float y = fr_y(base.rgb);
    float local = fr_y(near);
    float wide = fr_y(broad);
    float relief = max(bevel,cut);
    // The broad term relights carved edges. Preserve paint and recover
    // sub-panel contrast without sharpening the edge's baked shadow.
    float corr = clamp(wide-y,-.080,.080) * relief * (.46-.17*weather);
    corr += clamp(y-local,-.048,.048) * (.52-.44*relief);
    vec3 color = base.rgb * clamp(1. + corr / max(.08,y),.77,1.27);

    // Surface response follows the authored specular mask, not the local
    // light level. Exposed alloy, oxide/paint and stone have different grain.
    // Copper tags encode polished areas in the lower range of the mask.
    if (finish.c.x > 0.) spec = min(1.,spec * 1.85);
    float polish = smoothstep(.23,.85,spec);
    float deposit = finish.a.z * (1.-.66 * polish);
    float coat = (1.-smoothstep(.18,.58,spec)) * (1.-deposit);
    float metal = finish.a.y * (.76 + .45 * polish) * (1.-.79 * coat) * (1.-.90 * deposit);
    float rough = finish.a.x + .13*(.55-polish) + .12*coat + .19*deposit;
    float ao = 1. - .20*cut;
    float wear = bevel * (1.-cut) * (.72-.39*weather);
    // Matched narrow inlay on the floor and pillar (U 103..154/512).
    // The original is nearly neutral. The adjacent recessed border stays dark.
    if (trim > 0.)
    {
        float edge = abs(uv.x * 512. - 128.);
        float band = 1. - smoothstep(24.,26.,edge);
        float seat = smoothstep(24.,26.,edge) * (1.-smoothstep(29.,32.,edge));
        float satin = band * smoothstep(.12,.47,spec);
        rough = mix(rough, .38 + .05*weather, satin);
        metal = mix(metal, .105, satin);
        color = mix(color, vec3(fr_y(color)) * vec3(1.008,1.,.987), satin * .74);
        metal *= 1.-.72*seat;
        rough = mix(rough,.62,seat);
    }
    // Integer periods keep the micro-finish continuous across UV repeats.
    vec2 dim = vec2(pc.dims.xy);
    float grain = cad_vnoise(uv,dim*vec2(.0625,.5)) - .5;
    float grit = cad_vnoise(uv,dim*.25) - .5;
    vec2 fine = vec2(cad_hash21(floor(uv*dim),dim),cad_hash21(floor(uv*dim)+37.,dim)) - .5;
    slope += fine * (.020 + .048*deposit + .013*coat) + vec2(.004, .031)*grain*metal;
    // Use filtered detail for roughness only. Primary shading keeps the
    // native brush and scratches at the actual screen footprint. Balance
    // their mean response from the measured 565 detail-map luminance.
    float detail = 0.;
    float gain = 1.;
    if (finish.b.z > 0.)
    {
        vec2 freq = vec2(finish.b.z);
        vec2 span = freq * vec2(textureSize(src_micro,0)) / dim;
        ivec2 taps = clamp(ivec2(ceil(span * .5)),ivec2(1),ivec2(4));
        float accum = 0.;
        for (int j=0; j<taps.y; j++)
        for (int i=0; i<taps.x; i++)
        {
            vec2 offset = (vec2(i,j)+.5)/vec2(taps)-.5;
            accum += fr_y(fr_read(src_micro,(uv+offset/dim)*freq).rgb);
        }
        detail = clamp(accum / float(taps.x*taps.y) - finish.b.w,-.26,.18);
        gain = clamp((1.16 + .50*smoothstep(.70,.90,finish.b.w)) /
                     max(.5, 3.05*finish.b.w - 1.025), .70, 1.34);
    }
    float mottle = cad_vnoise(uv,dim/32.) - .5;
    float fleck = cad_vnoise(uv,dim/8.) - .5;
    color *= mix(1.22,1.,smoothstep(.22,.68,y));
    color *= 1. + .052*grit + .035*grain*metal + .082*wear + .069*mottle + .084*fleck;
    rough += -.36*detail + .047*grain*metal + .048*grit + .018*fine.x + .14*cut - .081*wear;
    rough = sqrt(rough*rough + variance);
    metal = mix(metal,.76,.24*wear) * (1.-.68*cut);
    vec3 n = normalize(vec3(slope.x,-slope.y,1.));
    float h = .89 - .422*depth;
    imageStore(out_albedo, xy, vec4(clamp(color,0.,1.),base.a));
    imageStore(out_normal, xy, vec4((n*127.+128.)/255.,h));
    imageStore(out_orm, xy, vec4(ao,clamp(rough,.20,.91),clamp(metal,0.,.89),(gain-.25)/1.5));
}
