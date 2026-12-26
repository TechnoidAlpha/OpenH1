#ifndef LIFEPOD_GLSL
#define LIFEPOD_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_BUMBLEBEE
#define PT_MAT_SCENERY_FAMILY_BUMBLEBEE 22u
#endif
void lp6_finish(uint p,vec3 base,vec4 orm,uint code,vec3 si,float gain,
                out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    diffuse=c*orm.r;f0=vec3(.04);f90=vec3(.93);emission=vec3(0.);
    if(z==7u){
        vec3 lamp=base.r>base.g*1.25?vec3(1.,.033,.008):vec3(.88,.94,1.);
        emission=lamp*(float(code&31u)/31.)*clamp(si,0.,1.)*max(gain,0.);
        diffuse*=.28;rough=clamp(orm.g,.21,.30);
    }else if(z==6u || z==5u){
        f0=z==6u?vec3(.045):vec3(.038);
        rough=z==6u?clamp(orm.g,.397,.53):clamp(orm.g,.452,.654);
    }else if(z==3u){
        diffuse*=p==2u?.81:.64;
        f0=vec3(.031);rough=clamp(orm.g,.66,.83);
    }else if(z==2u){
        diffuse*=.92;f0=vec3(.045);rough=clamp(orm.g,.4,.56);
    }else{
        float met=z==0u?.74:z==1u?.53:.68;
        vec3 tint=z==0u?vec3(.327,.321,.30):z==1u?vec3(.073,.081,.087):vec3(.16,.17,.185);
        vec3 dye=c/(1.+1.93*c);
        diffuse=(dye+.17*tint)*(1.-met)*orm.r;
        f0=mix(vec3(.04),tint+.60*dye,met);
        rough=clamp(orm.g,.30,.64);
    }
}
#ifndef WAVE6_UNIT
void lp6_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    float lod=clamp(log2(max(1.,512.*max(length(dx),length(dy)))),0.,9.);
    float edge=exp2(ceil(lod))/1024.;
    vec2 tc=clamp(fract(uv),edge,1.-edge);
    uint p=hot.astra_prof;
    vec2 offset=vec2(p&1u,(p>>1u)&1u);
    tc=.5*(tc+offset);
    vec2 tag_uv=.5*(fract(uv)+offset);
    vec4 orm=textureLod(hit_textures[nonuniformEXT(hot.orm_slot)],tc,lod);
    uint tag=uint(round(255.*pbr_texel(hot.orm_slot,tag_uv,vec2(0),vec2(0),true).a));
    lp6_finish(p,base,orm,tag,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    s.sss_profile=0u;
    s.aux_weight=0.;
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
