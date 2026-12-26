// Local BSP imports. Only the circuit sheet has panel relief. The other
// sheets are flat finishes, including a plate without the ship's 6x bump.
// Remove alternating diagonal steps along the edge, without filtering
// across it into the opposing shoulder. All coordinates wrap in tile space.
vec2 mp_shoulder(vec2 uv, vec2 texel)
{
    vec2 u = vec2(texel.x,0.), v = vec2(0.,texel.y);
    vec2 center = fr_read(src_bump,uv).xy;
    vec2 around = .25*(fr_read(src_bump,uv+u).xy + fr_read(src_bump,uv-u).xy
                      +fr_read(src_bump,uv+v).xy + fr_read(src_bump,uv-v).xy);
    vec2 guide = mix(center,around,.65) - 128./255.;
    vec2 along = texel * vec2(guide.y,-guide.x) / max(.036,length(guide));
    vec2 tap = .82*along;
    vec3 sm = .40*fr_read(src_bump,uv).xyz
            + .24*(fr_read(src_bump,uv+tap).xyz + fr_read(src_bump,uv-tap).xyz)
            + .06*(fr_read(src_bump,uv+2.*tap).xyz + fr_read(src_bump,uv-2.*tap).xyz);
    vec3 n = (sm*255.-128.) / 127.;
    vec2 slope = n.xy / max(.58,n.z);
    return slope * (1.18*smoothstep(.017,.20,length(slope)));
}

void mp_bake(ivec2 xy, vec2 uv, CadOp finish)
{
    vec2 dim = vec2(pc.dims.xy);
    vec2 texel = 1. / vec2(textureSize(src_base,0));
    vec2 p = uv / texel - .5;
    vec2 f = fract(p);
    vec2 st = (floor(p) + mix(f,smoothstep(vec2(0.),vec2(1.),f),.56) + .5) * texel;
    vec4 base = fr_read(src_base,st);
    vec3 color = base.rgb;
    int kind = int(finish.b.y);
    vec2 slope = vec2(0.);
    float depth = 0., joint = 0.;
    float rough = finish.a.x, metal = finish.a.y;
    float grain = cad_vnoise(uv,dim*vec2(.5,.0625)) - .5;
    float fleck = cad_vnoise(uv,dim*.375) - .5;
    vec2 grit = vec2(cad_hash21(vec2(xy),dim),cad_hash21(vec2(xy.yx)+17.,dim.yx)) - .5;

    if (kind == 2 && finish.b.x > 0.)
    {
        vec3 bump = (fr_read(src_bump,st).xyz * 255. - 128.) / 127.;
        slope = bump.xy / max(.58,bump.z) * finish.a.z;
    }

    if (kind == 1)
    {
        // Register both shoulders in source texels. Printed cyan pins and
        // flat color breaks cannot dig grooves. Never brighten dark insets.
        slope = mp_shoulder(uv,texel) * finish.a.z;
        depth = max(fr_inward(uv,texel), .78 * fr_inward(uv,1.85*texel)) * finish.a.w;
        joint = smoothstep(.065,.64,depth);
        float rim = smoothstep(.12,.49,length(slope)) * (1.-joint);
        float shoulder = rim * (1.-smoothstep(.19,.46,depth));
        float coat = smoothstep(.31,.64,base.a);
        float pin = smoothstep(.065,.22,base.b-base.r);
        vec2 u = vec2(1.65*texel.x,0.), v = vec2(0.,1.65*texel.y);
        float broad = .25 * fr_y(fr_read(src_base,st-u).rgb + fr_read(src_base,st+u).rgb
                                + fr_read(src_base,st-v).rgb + fr_read(src_base,st+v).rgb);
        float y = fr_y(color);
        float glint = clamp((y-broad)/max(y,.1),0.,.32);
        // The diffuse plate carries baked fill as well as edge highlights.
        // Remove it from the matte substrate only. Preserve the pin pigment.
        float powder = .069*fleck + .043*grain + .046*grit.x;
        float substrate = .825 + powder - .44*glint*rim - .065*joint;
        color *= mix(substrate,1.,pin);
        metal *= .31 + .69*coat;
        metal = mix(metal,.44,.65*shoulder) * (1.-.70*joint);
        rough += .11*(1.-coat) - .18*shoulder + .110*joint;
        slope += .033*grit;
    }
    else
    {
        if (kind == 2 && finish.b.z > 0.)
        {
            // Two source texels per baked pixel. Retain the stock color
            // sample in PT, couple wear to roughness and slope here.
            vec2 q = uv * finish.b.z;
            vec2 d = .25 * finish.b.z / dim;
            vec2 e = vec2(d.x,-d.y);
            float a = fr_y(fr_read(src_micro,q-d).rgb);
            float b = fr_y(fr_read(src_micro,q+e).rgb);
            float c = fr_y(fr_read(src_micro,q-e).rgb);
            float h = fr_y(fr_read(src_micro,q+d).rgb);
            float scratch = clamp(finish.b.w - .25*(a+b+c+h),-.12,.32);
            slope += .163 * vec2(b+h-a-c,c+h-a-b);
            rough += .41 * scratch;
            metal -= .28 * scratch;
            // Match the violet pigment and the darker scuffed coating.
            color *= vec3(1.028,1.,1.018) * (1. - 1.02*scratch);
        }
        if (kind == 3)
            color *= pow(vec3(1.14,.68,1.38),vec3(1./2.2));
        float polish = smoothstep(.39,.50,base.a);
        rough += .072*(.5-polish);
        metal *= .76 + .24*polish;
        slope += vec2(.042*grain,0.) + .035*grit;
        color *= 1. + .041*grain + .034*fleck;
    }
    rough += .048*grain + .042*fleck;
    vec3 n = normalize(vec3(slope.x,-slope.y,1.));
    imageStore(out_albedo,xy,vec4(clamp(color,0.,1.),base.a));
    imageStore(out_normal,xy,vec4((n*127.+128.)/255.,.89-.43*depth));
    imageStore(out_orm,xy,vec4(1.-.23*joint,clamp(rough,.16,.86),metal,.5));
}
