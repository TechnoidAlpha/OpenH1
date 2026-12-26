#ifndef CAPTAIN_GLSL
#define CAPTAIN_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_CAPTAIN
#define PT_MAT_SCENERY_FAMILY_CAPTAIN 35u
#endif
uint ck_step(uint p,uint code){return (code>>5u)!=3u?0u:p==1u?12u:p==0u?7u:0u;}
void ck_finish(uint p,vec3 base,vec4 orm,uint code,vec3 si,float gain,
               out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=code>>5u;
    vec3 c=pow(clamp(base,0.,1.),vec3(2.2));
    diffuse=c*orm.r;f0=vec3(.035);f90=vec3(1.);rough=orm.g;emission=vec3(0.);
    if(z==0u){
        diffuse=(.013+vec3(.86,.92,.72)*c)*orm.r;
        rough=clamp(rough,.64,.82);
    }else if(z==1u){
        diffuse*=vec3(.84,.71,.61);f0=vec3(.042);rough=clamp(rough,.4,.57);
    }else if(z==2u){
        f0=vec3(.47,.315,.117)+.19*c;
        f90=vec3(.99,.94,.79);diffuse*=.18;rough=clamp(rough,.29,.415);
    }else if(z==3u){f0=vec3(.032);rough=clamp(rough,.41,.56);}
    else if(z==4u){f0=vec3(.026);f90=vec3(.32);rough=clamp(rough,.72,.86);}
    else if(z==5u){rough=clamp(rough,.33,.48);}
    else if(z==6u){f0=vec3(.026);rough=clamp(rough,.138,.195);}
    else{f0=vec3(.029);rough=clamp(rough,.70,.84);}
}
#ifndef WAVE6_UNIT
void ck_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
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
    ck_finish(p,base,orm,tag,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    s.sss_profile=0u;
    s.aux_weight=float(ck_step(p,tag))/14.;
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
