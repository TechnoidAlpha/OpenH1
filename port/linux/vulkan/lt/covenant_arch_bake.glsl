// Covenant ship SENV. The Xbox plate normal spans six repeats on both
// floors, while the hull uses a half-resolution sheet with one repeat.
// Always search for opposing normals in the bump map's own texel space.
void cov_bake(ivec2 xy, vec2 uv, CadOp finish)
{
    vec2 size = vec2(textureSize(src_base,0));
    vec2 p = uv * size - .5;
    vec2 f = fract(p);
    vec2 st = (floor(p) + mix(f, smoothstep(vec2(0.),vec2(1.),f),.48) + .5) / size;
    vec4 base = fr_read(src_base,st);
    vec2 q = uv * finish.b.x;
    vec2 delta = 1. / vec2(textureSize(src_bump,0));
    vec4 bump = fr_read(src_bump,q);
    vec3 source = (bump.xyz * 255. - 128.) / 127.;
    vec2 slope = source.xy / max(.56,source.z);
    slope *= finish.a.z * smoothstep(.018,.062,length(slope));
    float depth = max(fr_inward(q,delta), max(.90 * fr_inward(q,2.*delta),
                      .68 * fr_inward(q,3.6*delta))) * finish.a.w;
    float joint = smoothstep(.055,.69,depth);
    float rim = smoothstep(.055,.42,length(slope)) * (1.-joint);

    // Remove baked highlights and shadows only at the modeled shoulders.
    // Preserve the colors and darkness of printed glyphs and window masks.
    vec2 u = vec2(2.5/size.x,0.), v = vec2(0.,2.5/size.y);
    vec3 broad = .25 * (fr_read(src_base,st-u).rgb + fr_read(src_base,st+u).rgb
                      + fr_read(src_base,st-v).rgb + fr_read(src_base,st+v).rgb);
    float y = fr_y(base.rgb);
    float relight = clamp(fr_y(broad)-y,-.075,.075) * (.41*rim+.32*joint);
    vec3 color = base.rgb * clamp(1. + relight / max(.09,y),.81,1.19);
    // Store Engine's linear floor tint in the gamma-encoded albedo once.
    if (finish.b.y > 0.)
        color *= pow(vec3(1.14,.68,1.38),vec3(1./2.2));

    float polish = smoothstep(.16,.90,base.a * bump.a);
    float metal = finish.a.y * mix(.51,1.,polish);
    float rough = finish.a.x + .145 * (1.-polish);
    float detail = 0.;
    vec2 dim = vec2(pc.dims.xy);
    if (finish.b.z > 0.)
    {
        // Filter the repeated brush/scratch sheet to the bake footprint.
        // Primary shading uses the original micro sample at screen resolution.
        vec2 repeatUV = uv * finish.b.z;
        vec2 span = finish.b.z / dim;
        vec2 off = span * .25;
        vec2 crossOff = vec2(off.x,-off.y);
        vec3 avg = .25 * (fr_read(src_micro,repeatUV-off).rgb + fr_read(src_micro,repeatUV+off).rgb
                        + fr_read(src_micro,repeatUV-crossOff).rgb + fr_read(src_micro,repeatUV+crossOff).rgb);
        detail = clamp(fr_y(avg) - finish.b.w,-.28,.18);
    }
    float grain = cad_vnoise(uv,dim*vec2(.0625,.5)) - .5;
    float fleck = cad_vnoise(uv,dim*.25) - .5;
    rough += .037*grain + .029*fleck - .34*detail + .155*joint - .064*rim;
    metal = mix(metal,.90,.34*rim) * (1.-.56*joint);
    color *= 1. + .033*grain + .032*fleck + .064*rim;
    vec3 n = normalize(vec3(slope.x,-slope.y,1.));
    imageStore(out_albedo,xy,vec4(clamp(color,0.,1.),base.a));
    imageStore(out_normal,xy,vec4((n*127.+128.)/255.,.89-.43*depth));
    imageStore(out_orm,xy,vec4(1.-.22*joint,clamp(rough,.16,.86),metal,.5));
}
