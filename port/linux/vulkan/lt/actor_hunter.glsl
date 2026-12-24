#ifndef ACTOR_HUNTER_GLSL
#define ACTOR_HUNTER_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_HUNTER
#define PT_MAT_SCENERY_FAMILY_HUNTER 30u
#endif
void hu_finish(vec3 base,vec4 orm,uint tag,vec3 si,float gain,
               out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=tag>>5u;
    vec3 linear=pow(clamp(base,0.,1.),vec3(2.2));
    diffuse=linear*orm.r;
    f0=vec3(.04);f90=vec3(1.);emission=vec3(0.);rough=orm.g;
    if(z==0u){
        f0=vec3(.036);
        diffuse=(linear*vec3(1.42,1.17,.82)+vec3(.022,.004,.001))*orm.r;
        rough=clamp(rough,.36,.50);
    }else if(z==1u || z==6u || z==7u){
        float metal=z==1u?.81:z==7u?.67:.47;
        vec3 dye=linear/(1.+2.6*linear);
        vec3 cobalt=z==7u?vec3(.21,.24,.30):z==6u?vec3(.035,.054,.087):vec3(.060,.131,.32);
        diffuse=(dye+.18*cobalt)*(1.-metal)*orm.r;
        f0=mix(vec3(.048),cobalt+dye*.62,metal);
        f90=vec3(.84,.69,1.);
        rough=clamp(rough,.275,.58);
        pbr_fold_coat(z==1u?.62:.18,diffuse,f0,rough,f90);
    }else if(z==4u || z==5u){
        vec3 lamp=z==4u?vec3(.084,1.,.048):vec3(1.,.48,.105);
        emission=lamp*clamp(si,0.,1.)*(float(tag&31u)/31.)*max(gain,0.)*(z==4u?2.25:1.55);
        diffuse*=.24;
        rough=.225;
    }else if(z==2u){
        diffuse*=.68;
        rough=clamp(rough,.64,.79);
    }else{
        diffuse*=.65;
        f0=vec3(.077)+min(.12*linear,vec3(.043));
        rough=clamp(rough,.43,.63);
    }
}
#ifndef WAVE3_UNIT
void hu_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    vec4 orm=pbr_texel(hot.orm_slot,uv,dx,dy,false);
    uint tag=uint(round(255.*pbr_texel(hot.orm_slot,uv,vec2(0),vec2(0),true).a));
    hu_finish(base,orm,tag,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
    if((hot.astra_prof==3u || hot.astra_prof==4u) && (tag>>5u)==0u){
        s.aux_weight=12./14.;
        s.sss_profile=1u;
    }
    s.authored_rough=true;
    s.disable_toksvig=true;
    if(!secondary_diffuse){
        vec3 raw=pbr_texel(hot.normal_slot,uv,dx,dy,false).rgb;
        vec3 n=ctx.has_derivs
            ? pbr_decode_dx_normal_derivs(raw,ctx.geo_n,ctx.dpx,ctx.dpy,dx,dy,ctx.tbn)
            : pbr_decode_dx_normal_tbn(raw,ctx.tbn,ctx.geo_n);
        if(dot(n,ctx.flat_n)<0.) n=-n;
        s.normal=dot(n,ctx.view_dir)>0.?n:ctx.flat_n;
    }
}
#endif
#endif
