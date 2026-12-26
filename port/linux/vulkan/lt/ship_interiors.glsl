#ifndef sh9_GLSL
#define sh9_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_SHIP_INTERIORS
#define PT_MAT_SCENERY_FAMILY_SHIP_INTERIORS 43u
#endif
#ifndef sh9_BAKE
uvec3 sh9_layout(uint p){
    if(p<2u) return uvec3(p-0u,1024u,1u);
    if(p<4u) return uvec3(p-2u,512u,1u);
    if(p<6u) return uvec3(p-4u,256u,1u);
    return uvec3(0,1024,1);
}
#endif
void sh9_finish(uint p,vec3 base,vec4 orm,uint code,vec3 cc,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    float mask=float(code&31u)/31.;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    float y=dot(base,vec3(.25,.625,.125));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    float level=smoothstep(.055,.659,y);
    if(z==0u){
        diffuse=mix(vec3(.032,.025,.086),vec3(.142,.109,.257),level)*orm.r;
        f0=mix(vec3(.077,.07,.129),vec3(.163,.15,.229),level);
    }else if(z==1u || z==7u){
        diffuse=(vec3(.017,.019,.029)+.158*c)*orm.r;
        f0=(z==1u?vec3(.26,.278,.319):vec3(.14,.147,.176))*(.6+.46*level);
    }else if(z==4u){
        float bmx=max(base.r,max(base.g,base.b));
        diffuse=.002+.33*c;f0=vec3(.042);
        emission=smoothstep(.015,.075,bmx)*(.90*c)*mask*clamp(si,0.,1.)*clamp(gain,0.,1.);
    }else if(z==5u){
        diffuse=.004+.68*c;f0=vec3(.026);
    }else{
        diffuse=(vec3(.006,.007,.014)+(z==6u?.51:.32)*c)*orm.r;
        f0=vec3(z==3u?.027:z==6u?.048:.034);
    }
    if(p==0u){diffuse*=cc;emission*=cc;}

}
#ifndef WAVE9_UNIT
void sh9_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
              bool secondary_diffuse,inout PbrSurface s){
    uint p=hot.astra_prof;
    uvec3 grid=sh9_layout(p);
    float side=float(grid.y);
    float lod=clamp(log2(max(1.,side*max(length(dx),length(dy)))),0.,log2(side));
    float edge=.5*exp2(ceil(lod))/side;
    vec2 offset=vec2(grid.x&1u,grid.x>>1u),dim=vec2(2.,float(grid.z));
    vec2 tc=(clamp(fract(uv),edge,1.-edge)+offset)/dim;
    ivec2 at=ivec2(offset*side+min(floor(fract(uv)*side),vec2(side-1.)));
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint code=uint(round(255.*texelFetch(hit_textures[nonuniformEXT(hot.orm_slot)],at,0).a));
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    vec3 tint=vec3(1.);
    if(p==0u)tint=mix(tint,clamp(ctx.inst_cc,0.,1.),pbr_texel(hot.multi_slot,uv,dx,dy,false).b);
    sh9_finish(p,base,orm,code,tint,ctx.inst_si,cold.emission_scale,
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
