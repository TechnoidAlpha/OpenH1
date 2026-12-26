#ifndef lm8_GLSL
#define lm8_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_LANDMARKS
#define PT_MAT_SCENERY_FAMILY_LANDMARKS 42u
#endif
#ifndef lm8_BAKE
uvec3 lm8_layout(uint p){
    if(p<4u) return uvec3(p-0u,1024u,2u);
    if(p<8u) return uvec3(p-4u,512u,2u);
    if(p<12u) return uvec3(p-8u,512u,2u);
    if(p<16u) return uvec3(p-12u,512u,2u);
    return uvec3(0,1024,1);
}
#endif
void lm8_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    float value=.62+.68*smoothstep(.035,.65,y);
    if(z==3u || z==6u){
        vec3 tint=z==3u?clamp(cc,0.,1.):vec3(1.);
        float gainScale=p==2u?.57:p==10u?.81:.94;
        float bmx=max(base.r,max(base.g,base.b));
        diffuse=(.002+.34*c)*tint;
        f0=vec3(.039);
        emission=smoothstep(.015,.075,bmx)*(.85*c)*gainScale*mask*tint*clamp(si,0.,1.)*clamp(gain,0.,1.);
    }else if(z==0u){
        vec3 tint=p==3u?mix(vec3(1.),clamp(cc,0.,1.),mask):vec3(1.);
        diffuse=(.009+.74*c)*orm.r*tint;
        f0=vec3(p==7u?.042:.048);
    }else if(z==1u){
        diffuse=(vec3(.012,.013,.016)+.31*c)*orm.r;
        f0=vec3(.135,.144,.152)*value;
    }else if(z==2u){
        diffuse=(vec3(.006,.007,.009)+.53*c)*orm.r;
        f0=vec3(.033);
    }else if(z==4u){
        diffuse=(vec3(.019,.022,.026)+.224*c)*orm.r;
        f0=vec3(.157,.18,.207)*value;
    }else if(z==5u){
        diffuse=(vec3(.025,.014,.009)+.11*c)*orm.r;
        f0=vec3(.395,.222,.129)*value;
        f90=vec3(1.,.921,.872);
    }else{
        diffuse=(.004+.28*c)*orm.r;f0=vec3(.028);
    }

}
#ifndef WAVE8_UNIT
void lm8_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    uvec3 grid=lm8_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    lm8_finish(p,base,orm,code,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
               s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    s.authored_rough=true;
    s.disable_toksvig=true;
    if(!secondary_diffuse){
        vec3 raw=textureLod(hit_textures[nonuniformEXT(hot.normal_slot)],tc,lod).rgb;
        vec3 n=ctx.has_derivs
            ? pbr_decode_dx_normal_derivs(raw,ctx.geo_n,ctx.dpx,ctx.dpy,dx,dy,ctx.tbn)
            : pbr_decode_dx_normal_tbn(raw,ctx.tbn,ctx.geo_n);
        if(dot(n,ctx.flat_n)<0.) n=-n;
        s.normal=dot(n,ctx.view_dir)>0.?n:ctx.flat_n;
    }
}
#endif
#endif
