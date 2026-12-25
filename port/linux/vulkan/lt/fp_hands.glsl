#ifndef fh7_GLSL
#define fh7_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_FP_HANDS
#define PT_MAT_SCENERY_FAMILY_FP_HANDS 37u
#endif
#ifndef fh7_BAKE
uvec3 fh7_layout(uint p){
    if(p<2u) return uvec3(p-0u,2048u,1u);
    return uvec3(0,1024,1);
}
#endif
void fh7_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    if(z==0u){
        vec3 olive=mix(vec3(.041,.063,.012),vec3(.11,.139,.034),smoothstep(.09,.73,y));
        vec3 ccBase=.008+.272*pow(mix(vec3(.14),clamp(cc,0.,1.),.86),vec3(2.2));
        diffuse=(p==2u?mix(olive,ccBase*(.78+.40*y),mask):olive)*orm.r;
        f0=vec3(.052,.054,.041);
    }else if(z==1u) diffuse=vec3(.132,.113,.068)*orm.r;
    else if(z==2u){diffuse=vec3(.032,.032,.029)*orm.r;f0=vec3(.38,.37,.33);}
    else{
        diffuse=vec3(.91,.98,1.06)*(.0046+.037*smoothstep(.025,.53,y))*orm.r;
        f0=vec3(z==7u?.027:z==6u?.044:.035);
    }

}
#ifndef WAVE7_UNIT
void fh7_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    uvec3 grid=fh7_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    fh7_finish(p,base,orm,code,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
               s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    vec4 detail=textureLod(hit_textures[nonuniformEXT(hot.normal_slot)],tc,lod);
    s.diffuse*=.25+1.5*detail.a;
    s.authored_rough=true;
    s.disable_toksvig=true;
    if(!secondary_diffuse){
        vec3 raw=detail.rgb;
        vec3 n=ctx.has_derivs
            ? pbr_decode_dx_normal_derivs(raw,ctx.geo_n,ctx.dpx,ctx.dpy,dx,dy,ctx.tbn)
            : pbr_decode_dx_normal_tbn(raw,ctx.tbn,ctx.geo_n);
        if(dot(n,ctx.flat_n)<0.) n=-n;
        s.normal=dot(n,ctx.view_dir)>0.?n:ctx.flat_n;
    }
}
#endif
#endif
