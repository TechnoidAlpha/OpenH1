#ifndef mg7_GLSL
#define mg7_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_MAGNUM
#define PT_MAT_SCENERY_FAMILY_MAGNUM 38u
#endif
#ifndef mg7_BAKE
uvec3 mg7_layout(uint p){
    if(p<4u) return uvec3(p-0u,1024u,2u);
    if(p<6u) return uvec3(p-4u,2048u,1u);
    return uvec3(0,1024,1);
}
#endif
void mg7_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    float value=.65+.61*mask;
    if(z==0u){
        diffuse=vec3(.069,.073,.084)*orm.r*value;
        f0=vec3(.39,.421,.465)*(.78+.31*mask);
    }else if(z==7u){
        diffuse=vec3(.018,.021,.026)*orm.r*value;
        f0=vec3(.189,.207,.239)*value;
    }else if(z==1u){
        diffuse=vec3(.023,.024,.031)*orm.r*value;
        f0=vec3(.055,.058,.067);
    }else if(z==2u){
        diffuse=vec3(.024,.017,.019)*orm.r*value;f0=vec3(.029);
    }else if(z==3u){
        diffuse=vec3(.028,.019,.008)*orm.r;f0=vec3(.58,.377,.152)*value;
        f90=vec3(1.,.96,.83);
    }else if(z==6u){
        diffuse=vec3(.001);f0=vec3(.0397);
    }else{
        diffuse=z==4u?vec3(.43,.008,.004):vec3(.546,.224,.023);
        f0=vec3(.043);
        emission=(z==4u?vec3(.043,.00055,.00023):vec3(.48,.185,.014))*clamp(si,0.,1.)*clamp(gain,0.,1.);
    }

}
#ifndef WAVE7_UNIT
void mg7_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    uvec3 grid=mg7_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=p>=4u?vec3(0.):pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    mg7_finish(p,base,orm,code,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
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
