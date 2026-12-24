#ifndef VEHICLE_SPIRIT_GLSL
#define VEHICLE_SPIRIT_GLSL
#ifndef PT_MAT_SCENERY_FAMILY_SPIRIT
#define PT_MAT_SCENERY_FAMILY_SPIRIT 21u
#endif
void sp_finish(vec3 base,vec4 orm,uint tag,vec3 cc,vec3 si,float gain,
               out vec3 diffuse,out vec3 f0,out vec3 f90,out vec3 emission,out float rough){
    uint z=tag>>5u;
    vec3 linear=pow(clamp(base,0.,1.),vec3(2.2));
    diffuse=linear*orm.r;
    f0=vec3(.04);f90=vec3(1.);emission=vec3(0.);rough=orm.g;
    if(z==1u){
        // Compress the baked sky streaks before the physical coat response.
        vec3 dye=linear/(1.+linear*1.48);
        float metal=clamp(orm.b,.66,.9);
        diffuse=dye*(1.-metal)*orm.r;
        f0=mix(vec3(.048),vec3(.095,.096,.164)+.71*dye,metal);
        f90=vec3(.84,.78,1.);
        rough=clamp(rough,.24,.49);
        pbr_fold_coat(.58,diffuse,f0,rough,f90);
    } else if(z==5u){
        vec3 light=clamp(si,0.,1.)*(float(tag&31u)/31.);
        emission=pow(base*light,vec3(2.2))*2.2*max(gain,0.);
        diffuse*=1.-.9*max(light.r,max(light.g,light.b));
        rough=.225;
    } else if(z==3u){
        diffuse*=.65;rough=clamp(rough,.60,.75);
    } else {
        float metal=z==0u?.27:(z==2u?.62:(z==6u?.5:.69));
        f0=mix(vec3(.04),.125+.54*linear,metal);
        diffuse*=1.-metal;
        rough=clamp(rough,z==0u?.51:(z==2u?.39:.31),.68);
    }
}
#ifndef WAVE2_UNIT
void sp_eval(PbrEvalContext ctx,PbrMatHot hot,PbrMatCold cold,vec2 uv,vec2 dx,vec2 dy,
             bool secondary_diffuse,inout PbrSurface s)
{
    vec3 base=pbr_texel(hot.albedo_slot,uv,dx,dy,false).rgb;
    vec4 orm=pbr_texel(hot.orm_slot,uv,dx,dy,false);
    uint tag=uint(round(255.*pbr_texel(hot.orm_slot,uv,vec2(0),vec2(0),true).a));
    sp_finish(base,orm,tag,ctx.inst_cc,ctx.inst_si,cold.emission_scale,
              s.diffuse,s.f0,s.f90,s.emission,s.roughness);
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
