#ifndef fn9_GLSL
#define fn9_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_FINALE
#define PT_MAT_SCENERY_FAMILY_FINALE 45u
#endif
#ifndef fn9_BAKE
uvec3 fn9_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<4u) return uvec3(p-2u,512u,1u);
    if(p<8u) return uvec3(p-4u,512u,2u);
    if(p<16u) return uvec3(p-8u,256u,4u);
    return uvec3(0,1024,1);
}
#endif
void fn9_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    float level=.66+.54*smoothstep(.026,.59,y);
    if(z==4u || z==7u){
        diffuse=.002+.25*c;
        f0=vec3(.04);
        float energy=p<=1u?.44:p==5u?.56:z==7u?.92:.74;
        emission=energy*(c+.009)*mask*clamp(si,0.,1.)*clamp(gain,0.,1.);
    }else if(p==3u){
        diffuse=(.008+.78*c);f0=vec3(.027);
    }else if(z==0u){
        diffuse=(vec3(.009,.011,.014)+.38*c)*orm.r;
        f0=vec3(.079,.09,.106)*level;
    }else if(z==1u){
        diffuse=(.013+.175*c)*orm.r;
        f0=(p==11u?vec3(.595,.358,.079):vec3(.228,.243,.269))*level;
    }else if(z==6u){
        diffuse=(vec3(.031,.021,.067)+.41*c)*orm.r;
        f0=vec3(.106,.086,.169)*level;
    }else if(z==3u){
        diffuse=.005+.74*c;
        f0=vec3(.026);
    }else if(z==5u){
        diffuse=(.004+.24*c)*orm.r;f0=vec3(.027);
    }else if(p==13u){
        diffuse=(vec3(.009,.019,.004)+.76*c)*orm.r;f0=vec3(.034);
    }else{
        diffuse=(.007+.57*c)*orm.r;f0=vec3(.035);
    }

}
#ifndef WAVE9_UNIT
// The draw has neither a color texture nor a multipurpose texture.
// Natural colors come from the instance. Do not add a second light to the scene.
void fn9_lens(uint p,vec3 si,vec3 cc,float gain,vec3 radiosity,
              out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emit,out float rough){
    vec3 signal=clamp(si,0.,1.);
    vec3 tint=mix(vec3(1.),clamp(cc,0.,1.),.78);
    vec3 offColor=p==14u?vec3(.063,.069,.073):vec3(.044,.051,.069);
    diffuse=offColor*tint*(1.-.70*max(signal.r,max(signal.g,signal.b)));
    f0=vec3(.039);
    f90=vec3(1.);
    rough=p==14u?.314:.367;
    emit=any(greaterThan(radiosity,vec3(0.)))?max(radiosity,vec3(0.)):
         2.2*max(gain,0.)*pow(signal*clamp(cc,0.,1.),vec3(2.2));
}
#ifndef LENS_UNIT
void fn9_lens_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,inout PbrSurface s){
    vec3 rad=(hot.flags & PBR_MAT_HAS_RADIOSITY_EMIT)!=0u?cold.emit_rad:vec3(0.);
    fn9_lens(hot.astra_prof,ctx.inst_si,ctx.inst_cc,cold.emission_scale,rad,
        s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    s.authored_rough=true;
    s.disable_toksvig=true;
}
#endif

void fn9_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    uvec3 grid=fn9_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    fn9_finish(p,base,orm,code,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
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
