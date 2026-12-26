#ifndef sp8_GLSL
#define sp8_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_SPECIALS
#define PT_MAT_SCENERY_FAMILY_SPECIALS 40u
#endif
#ifndef sp8_BAKE
uvec3 sp8_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<6u) return uvec3(p-2u,512u,2u);
    if(p<10u) return uvec3(p-6u,256u,2u);
    return uvec3(0,1024,1);
}
#endif
void sp8_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    float wear=smoothstep(.04,.57,y);
    if(z==0u){
        diffuse=(vec3(.014,.017,.021)+.25*min(c,vec3(.3)))*orm.r;
        f0=mix(vec3(.074,.082,.094),vec3(.197,.209,.223),wear);
    }else if(z==1u){
        diffuse=(vec3(.009,.009,.011)+.41*c)*orm.r;f0=vec3(.032);
    }else if(z==2u){
        diffuse=(vec3(.018,.013,.014)+.54*c)*orm.r;
        f0=vec3(.055,.052,.05);
    }else if(z==3u){
        diffuse=.006+.61*c;f0=vec3(.028);
    }else if(z==4u){
        bool warm=p==4u;
        diffuse=(warm?vec3(.062,.047,.016):vec3(.021,.025,.036))*(.68+.5*wear)*orm.r;
        f0=(warm?vec3(.314,.218,.082):vec3(.139,.154,.182))*(.8+.27*wear);
        if(warm)f90=vec3(.99,.936,.81);
    }else if(z==5u){
        diffuse=(vec3(.009,.025,.008)+.30*c)*orm.r;f0=vec3(.038);
    }else if(z==6u){
        diffuse=(vec3(.005,.011,.015)+.57*c)*orm.r;f0=vec3(.042,.049,.058);
    }else{
        diffuse=vec3(.027,.018,.006)*orm.r;f0=vec3(.598,.366,.097);
        f90=vec3(.99,.946,.77);
    }
    emission=clamp(si,0.,1.)*clamp(gain,0.,1.)*mask*c;

}
#ifndef WAVE8_UNIT
void sp8_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    uvec3 grid=sp8_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    sp8_finish(p,base,orm,code,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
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
