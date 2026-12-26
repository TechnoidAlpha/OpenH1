#ifndef ob8_GLSL
#define ob8_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_OBJECTIVES
#define PT_MAT_SCENERY_FAMILY_OBJECTIVES 41u
#endif
#ifndef ob8_BAKE
uvec3 ob8_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<6u) return uvec3(p-2u,512u,2u);
    if(p<10u) return uvec3(p-6u,512u,2u);
    if(p<18u) return uvec3(p-10u,512u,4u);
    return uvec3(0,1024,1);
}
#endif
void ob8_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    float lum=smoothstep(.02,.71,y);
    if(p==0u){
        diffuse=vec3(.012,.009,.006)+.64*c;
        f0=vec3(z==0u?.033:.025);
    }else if(z==2u){
        diffuse=vec3(.038,.025,.007)*orm.r;
        f0=vec3(.62,.393,.119)*(.57+.42*lum);
        f90=vec3(.99,.96,.825);
    }else if(z==3u){
        vec3 tint=mix(vec3(1.),clamp(cc,0.,1.),mask);
        diffuse=(p==4u?vec3(.062,.047,.026):vec3(.046,.048,.056))*orm.r*tint;
        f0=(p==4u?vec3(.252,.189,.095):vec3(.189,.203,.235))*(.75+.30*lum);
    }else if(z==4u){
        diffuse=vec3(.035,.036,.039)*orm.r;
        f0=vec3(.231,.242,.255)*(p==3u?1.27:.74+.29*lum);
    }else if(z==5u){
        diffuse=(vec3(.007,.006,.006)+.58*c)*orm.r;
        f0=vec3(.029);
    }else if(z==6u){
        // Printed ammunition art. A common exposure preserves the ink to paper ratio.
        diffuse=.59*c;f0=vec3(.021);
        emission=.47*mask*c*clamp(si,0.,1.)*clamp(gain,0.,1.);
    }else{
        diffuse=(vec3(.006,.008,.006)+.57*c)*orm.r;
        f0=vec3(z==7u?.036:.049);
    }

}
#ifndef WAVE8_UNIT
void ob8_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    uvec3 grid=ob8_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    ob8_finish(p,base,orm,code,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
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
